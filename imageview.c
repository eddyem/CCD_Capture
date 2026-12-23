 /*
 * This file is part of the CCD_Capture project.
 * Copyright 2022 Edward V. Emelianov <edward.emelianoff@gmail.com>.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

//#include <X11/Xlib.h> // XInitThreads();
#include <math.h>     // roundf(), log(), sqrt()
#include <pthread.h>
#include <signal.h>
#include <unistd.h>
#include <usefull_macros.h>

#include "ccdfunc.h"
#include "cmdlnopts.h"
#include "imageview.h"
#include "events.h"
#include "ccd_omp.h"
#include "socket.h" // for timestamp

extern void signals(int);

windowData *win = NULL; // main window (common variable for events.c)
static pthread_t GLUTthread = 0; // main GLUT thread
static int imequalize = FALSE;
static int initialized = 0; // ==1 if GLUT is initialized; ==0 after clear_GL_context

static void *Redraw(_U_ void *p);
static void createWindow();
static void RedrawWindow();
static void Resize(int width, int height);

/**
 * Init freeGLUT
 */
static void imageview_init(){
    FNAME();
    char *v[] = {"Image view window", NULL};
    int c = 1;
    if(initialized){
        WARNX(_("Already initialized!"));
        return;
    }
    //XInitThreads(); // we need it for threaded windows
    glutInit(&c, v);
    glutInitDisplayMode(GLUT_RGB | GLUT_DOUBLE | GLUT_DEPTH);
    // we should call desctructors before exiting
    //glutSetOption(GLUT_ACTION_ON_WINDOW_CLOSE, GLUT_ACTION_CONTINUE_EXECUTION);
    glutSetOption(GLUT_ACTION_ON_WINDOW_CLOSE, GLUT_ACTION_GLUTMAINLOOP_RETURNS);
    initialized = 1;
}

/**
 * calculate window properties on creating & resizing
 */
void calc_win_props(GLfloat *Wortho, GLfloat *Hortho){
    if(!win || ! win->image) return;
    float a, A, w, h, W, H;
    float Zoom = win->zoom;
    w = (float)win->image->w / 2.f;
    h = (float)win->image->h / 2.f;
    W = (float)win->w;
    H =(float) win->h;
    A = W / H;
    a = w / h;
    if(A > a){ // now W & H are parameters for glOrtho
        win->Daspect = (float)h / H * 2.f;
        W = h * A; H = h;
    }else{
        win->Daspect = (float)w / W * 2.f;
        H = w / A; W = w;
    }
    if(Wortho) *Wortho = W;
    if(Hortho) *Hortho = H;
    // calculate coordinates of center
    win->x0 = W/Zoom - w + win->x / Zoom;
    win->y0 = H/Zoom + h - win->y / Zoom;
}

/**
 * create window & run main loop
 */
static void createWindow(){
    DBG("ini=%d, win %s", initialized, win ? "yes" : "no");
    if(!initialized) return;
    if(!win) return;
    int w = win->w, h = win->h;
    DBG("create window with title %s", win->title);
    glutInitWindowSize(w, h);
    win->ID = glutCreateWindow(win->title);
    DBG("created GL_ID=%d", win->ID);
    glutReshapeFunc(Resize);
    glutDisplayFunc(RedrawWindow);
    glutKeyboardFunc(keyPressed);
    //glutSpecialFunc(keySpPressed);
    //glutMouseWheelFunc(mouseWheel);
    glutMouseFunc(mousePressed);
    glutMotionFunc(mouseMove);
    //glutIdleFunc(glutPostRedisplay);
    glutIdleFunc(RedrawWindow);
    DBG("init textures");
    glGenTextures(1, &(win->Tex));
    calc_win_props(NULL, NULL);
    win->zoom = 1. / win->Daspect;
    glEnable(GL_TEXTURE_2D);
    // the hext 4 lines need to unaligned storage
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
    glBindTexture(GL_TEXTURE_2D, win->Tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, win->image->w, win->image->h, 0,
            GL_RGB, GL_UNSIGNED_BYTE, win->image->rawdata);
    glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_BORDER);
    glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_BORDER);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
    glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    glDisable(GL_TEXTURE_2D);
    createMenu();
    DBG("Window opened");
}

static void killwindow(){
    if(!win) return;
    pthread_mutex_lock(&win->mutex);
    if(!win->killthread){
        // say threads to die
        win->killthread = 1;
    }
    usleep(100000);
    pthread_mutex_unlock(&win->mutex);
    if(win->menu){
        DBG("Destroy menu");
        glutDestroyMenu(win->menu);
        win->menu = 0;
    }
    if(win->ID){
        DBG("Destroy window");
        glutDestroyWindow(win->ID);
        win->ID = 0;
    }
    DBG("Delete textures");
    if(win->Tex){
        glDeleteTextures(1, &(win->Tex));
        win->Tex = 0;
    }
    if(GLUTthread){
        DBG("Leave mainloop");
        glutLeaveMainLoop();
        DBG("wait GLUTthread");
        pthread_join(GLUTthread, NULL);
        GLUTthread = 0;
    }
    DBG("main GL thread cancelled");
    initialized = 0;
    if(win){
        windowData *old = win;
        win = NULL;
        DBG("free(rawdata)");
        FREE(old->image->rawdata);
        DBG("free(image)");
        FREE(old->image);
        DBG("free(win)");
        FREE(old);
    }
    DBG("return");
    return;
}

/*
static void renderBitmapString(float x, float y, void *font, char *string, GLubyte *color){
    if(!initialized) return;
    char *c;
    int x1=x, W=0;
    for(c = string; *c; c++){
        W += glutBitmapWidth(font,*c);// + 1;
    }
    x1 -= W/2;
    glColor3ubv(color);
    glLoadIdentity();
    glTranslatef(0.,0., -150);
    //glTranslatef(x,y, -4000.);
    for (c = string; *c != '\0'; c++){
        glColor3ubv(color);
        glRasterPos2f(x1,y);
        glutBitmapCharacter(font, *c);
        //glutStrokeCharacter(GLUT_STROKE_ROMAN, *c);
        x1 = x1 + glutBitmapWidth(font,*c);// + 1;
    }
}*/


// Draw a coordinate grid over the image.
// The grid step is chosen from a "nice" set (1/2/5  10^k) so that about
// a dozen lines fit into the visible area; it therefore tracks the zoom
// automatically: zoomed in -> sub-pixel steps, zoomed out -> tens of pixels.
static void draw_grid(){
    if(!win || !win->image) return;
    GLfloat W, H;
    calc_win_props(&W, &H);   // half-extents of visible view in world units

    // visible rect in image pixel coordinates (origin at image centre)
    float xmin = (win->x - W) / win->zoom;
    float xmax = (win->x + W) / win->zoom;
    float ymin = (win->y - H) / win->zoom;
    float ymax = (win->y + H) / win->zoom;

    // clamp to the image bounds so the grid doesn't spill outside the frame
    float iw2 = win->image->w * 0.5f;
    float ih2 = win->image->h * 0.5f;
    if(xmin < -iw2) xmin = -iw2;
    if(xmax >  iw2) xmax =  iw2;
    if(ymin < -ih2) ymin = -ih2;
    if(ymax >  ih2) ymax =  ih2;
    if(xmin >= xmax || ymin >= ymax) return;

    // choose a "nice" step (1,2,5,10,20,50,...) for ~12 lines across
    float raw  = (xmax - xmin) / 12.f;
    float mag  = powf(10.f, floorf(log10f(raw)));
    float norm = raw / mag, step;
    if(norm < 1.5f)      step = mag;
    else if(norm < 3.5f) step = 2.f * mag;
    else if(norm < 7.5f) step = 5.f * mag;
    else                 step = 10.f * mag;

    glLineWidth(1.f);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

    // minor grid
    glColor4f(0.35f, 1.0f, 0.35f, 0.35f);
    glBegin(GL_LINES);
    int i0 = (int)ceilf(xmin / step), i1 = (int)floorf(xmax / step);
    for(int i = i0; i <= i1; ++i){
        float gx = i * step;
        glVertex2f(gx, ymin);
        glVertex2f(gx, ymax);
    }
    int j0 = (int)ceilf(ymin / step), j1 = (int)floorf(ymax / step);
    for(int j = j0; j <= j1; ++j){
        float gy = j * step;
        glVertex2f(xmin, gy);
        glVertex2f(xmax, gy);
    }
    glEnd();

    // axes (x=0, y=0) and image border, brighter
    glColor4f(0.35f, 1.0f, 0.35f, 0.9f);
    glBegin(GL_LINES);
    if(xmin <= 0.f && 0.f <= xmax){ glVertex2f(0.f, ymin); glVertex2f(0.f, ymax); }
    if(ymin <= 0.f && 0.f <= ymax){ glVertex2f(xmin, 0.f); glVertex2f(xmax, 0.f); }
    if(-iw2 >= xmin && -iw2 <= xmax){ glVertex2f(-iw2, ymin); glVertex2f(-iw2, ymax); }
    if( iw2 >= xmin &&  iw2 <= xmax){ glVertex2f( iw2, ymin); glVertex2f( iw2, ymax); }
    if(-ih2 >= ymin && -ih2 <= ymax){ glVertex2f(xmin, -ih2); glVertex2f(xmax, -ih2); }
    if( ih2 >= ymin &&  ih2 <= ymax){ glVertex2f(xmin,  ih2); glVertex2f(xmax,  ih2); }
    glEnd();

    glDisable(GL_BLEND);
#if 0
    glMatrixMode(GL_PROJECTION); glPushMatrix();
    glLoadIdentity();
    glOrtho(0, win->w, win->h, 0, -1, 1);   // 1 unit = 1 screen pixel, origin top-left
    glMatrixMode(GL_MODELVIEW); glPushMatrix();
    glLoadIdentity();
    glColor4f(1.f, 1.f, 1.f, 0.9f);
    char label[32];
    for(int i = i0; i <= i1; ++i){
        float gx = i * step;
        // world -> screen
        float sx = (win->x - win->zoom * gx + W) / (2.f * W) * win->w;
        if(sx < 2 || sx > win->w - 40) continue;   // cut near edges
        gx = -gx;
        if(step > 1) snprintf(label, sizeof label, "%d", (int)gx);
        else if(step < 0.1) snprintf(label, sizeof label, "%.2f", gx);
        else snprintf(label, sizeof label, "%g", gx);
        int totw = glutBitmapLength(GLUT_BITMAP_HELVETICA_10, (const unsigned char*)label);
        glRasterPos2f(sx - totw/2, win->h - 4);
        for(char *c = label; *c; ++c) glutBitmapCharacter(GLUT_BITMAP_HELVETICA_10, *c);
    }
    for(int j = j0; j <= j1; ++j){
        float gy = j * step;
        // world -> screen
        float sy = (H + win->zoom * gy - win->y) / (2.f * H) * win->h;
        if(sy < 2 || sy > win->h - 15) continue;   // cut near edges
        gy = -gy;
        if(step > 1) snprintf(label, sizeof label, "%d", (int)gy);
        else if(step < 0.1) snprintf(label, sizeof label, "%.2f", gy);
        else snprintf(label, sizeof label, "%g", gy);
        glRasterPos2f(4, sy - 2);
        for(char *c = label; *c; ++c) glutBitmapCharacter(GLUT_BITMAP_HELVETICA_10, *c);
    }
    glPopMatrix();
    glMatrixMode(GL_PROJECTION); glPopMatrix();
    glMatrixMode(GL_MODELVIEW);
#endif
}

static void RedrawWindow(){
//double t0 = dtime();
    //DBG("ini=%d, win=%s", initialized, win ? "yes" : "no");
    if(!initialized || !win || win->killthread) return;
    //if(pthread_mutex_trylock(&win->mutex)) return;
    pthread_mutex_lock(&win->mutex);
    GLfloat w = win->image->w, h = win->image->h;
    glutSetWindow(win->ID);
    glClearColor(0.0, 0.0, 0.5, 1.0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glLoadIdentity();
    glTranslatef(win->x, win->y, 0.);
    glScalef(-win->zoom, -win->zoom, 1.);
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, win->Tex);
    if(win->image->changed){
        DBG("Image changed!");
        glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, win->image->w, win->image->h, 0,
                GL_RGB, GL_UNSIGNED_BYTE, win->image->rawdata);
       /* glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, win->image->w, win->image->h,
                        GL_RGB, GL_UNSIGNED_BYTE, win->image->rawdata);*/
        win->image->changed = 0;
    }
    w /= 2.f; h /= 2.f;
    float lr = 1., ud = -1.; // flipping coefficients (mirror image around Y by default)
    if(win->flip & WIN_FLIP_LR) lr = -1.;
    if(win->flip & WIN_FLIP_UD) ud = 1.;
    glBegin(GL_QUADS);
        glTexCoord2f(1.0f, 1.0f); glVertex2f( -1.f*lr*w, ud*h ); // top right
        glTexCoord2f(1.0f, 0.0f); glVertex2f( -1.f*lr*w, -1.f*ud*h ); // bottom right
        glTexCoord2f(0.0f, 0.0f); glVertex2f(lr*w, -1.f*ud*h ); // bottom left
        glTexCoord2f(0.0f, 1.0f); glVertex2f(lr*w,  ud*h ); // top left
    glEnd();
    glDisable(GL_TEXTURE_2D);
    if(win->showgrid) draw_grid();
    glFinish();
    glutSwapBuffers();
    pthread_mutex_unlock(&win->mutex);
//DBG("redraw: %gs", dtime()-t0);
    usleep(1000);
}

/**
 * main freeGLUT loop
 * waits for global signals to create windows & make other actions
 */
static void *Redraw(_U_ void *arg){
    FNAME();
    createWindow();
    glutMainLoop();
    // cleanup after window closing
    win->menu = 0; // prevent deleting of non-existant menu and window
    win->ID = 0;
    win->killthread = 1; // kill all threads
    GLUTthread = 0; // prevent call of glutLeaveMainLoop
    DBG("\n\nCLOSE ALL after window closing");
    return NULL;
}

static void Resize(int width, int height){
    FNAME();
    if(!initialized) return;
    if(!initialized || !win || win->killthread) return;
    glutReshapeWindow(width, height);
    win->w = width;
    win->h = height;
    glViewport(0, 0, width, height);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    GLfloat W, H;
    calc_win_props(&W, &H);
    glOrtho(-W,W, -H,H, -1., 1.);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
}

/**
 * create new window, run thread & return pointer to its structure or NULL
 * asynchroneous call from outside
 * wait for window creating & return its data
 * @param title - header (copyed inside this function)
 * @param w,h   - image size
 * @param rawdata - NULL (then the memory will be allocated here with size w x h)
 *            or allocated outside data
 */
static void createGLwin(char *title, int w, int h, rawimage *rawdata){
    FNAME();
    if(!initialized) imageview_init();
    if(win) killwindow();
    win = MALLOC(windowData, 1);
    int wh = w * h;
    win->rawdata = MALLOC(uint8_t, wh);
    rawimage *raw;
    if(rawdata){
        raw = rawdata;
    }else{
        raw = MALLOC(rawimage, 1);
        if(raw){
            raw->rawdata = MALLOC(GLubyte, wh*3);
            raw->w = w;
            raw->h = h;
            raw->changed = 1;
            // raw->protected is zero automatically
        }
    }
    if(!raw || !raw->rawdata){
        FREE(raw);
        FREE(win);
        return;
    }
    win->title = strdup(title);
    win->image = raw;
    if(pthread_mutex_init(&win->mutex, NULL)){
        WARN(_("Can't init mutex!"));
        killwindow();
        return;
    }
    win->w = w;
    win->h = h;
    pthread_create(&GLUTthread, NULL, &Redraw, NULL);
}

/*
 * Coordinates transformation from CS of drawingArea into CS of picture
 * 		x,y - pointer coordinates
 * 		X,Y - coordinates of appropriate point at picture
 */
void conv_mouse_to_image_coords(int x, int y,
                                float *X, float *Y,
                                windowData *window){
    float a = window->Daspect / window->zoom;
    *X = (float)x * a - window->x0;
    *Y = window->y0 - (float)y * a;
}

void conv_image_to_mouse_coords(float X, float Y,
                                int *x, int *y,
                                windowData *window){
    float a = window->zoom / window->Daspect;
    *x = (int)roundf((X + window->x0) * a);
    *y = (int)roundf((window->y0 - Y) * a);
}

/**
 * Convert gray (unsigned short) into RGB components (GLubyte)
 * @argument L   - gray level (0..1)
 * @argument rgb - rgb array (GLubyte [3])
 */
static void gray2rgb(double gray, GLubyte *rgb){
    int i = gray * 4.;
    double x = (gray - (double)i * .25) * 4.;
    GLubyte r = 0, g = 0, b = 0;
    //r = g = b = (gray < 1) ? gray * 256 : 255;
    switch(i){
        case 0:
            g = (GLubyte)(255. * x);
            b = 255;
        break;
        case 1:
            g = 255;
            b = (GLubyte)(255. * (1. - x));
        break;
        case 2:
            r = (GLubyte)(255. * x);
            g = 255;
        break;
        case 3:
            r = 255;
            g = (GLubyte)(255. * (1. - x));
        break;
        default:
            r = 255;
    }
    *rgb++ = r;
    *rgb++ = g;
    *rgb   = b;
}

typedef enum{
    COLORFN_BWLINEAR,   // gray levels, linear
    COLORFN_BWNEG,      // gray levels, linear negate
    COLORFN_BWLOG,      // gray ln
    COLORFN_LINEAR,     // linear
    COLORFN_LOG,        // ln
    COLORFN_SQRT,       // sqrt
    COLORFN_POW,        // power
    COLORFN_MAX         // end of list
} colorfn_type;

static colorfn_type ft = COLORFN_BWLINEAR;

// all colorfun's should get argument in [0, 1] and return in [0, 1]
static double linfun(double arg){ return arg; } // bung for PREVIEW_LINEAR
static double negfun(double arg){ return 1. - arg; }
static double glogfun(double arg){ return 45.98590 * log(1.+arg); } // gray for log (arg in [0, 255])
static double logfun(double arg){ return log(1.+arg) / 0.6931472; } // for PREVIEW_LOG [log_2(x+1)]
static double powfun(double arg){ return arg * arg;}
static double (*colorfun)(double) = linfun; // default function to convert color

static void change_colorfun(colorfn_type f){
    DBG("New colorfn: %d", f);
    const char *cfn = NULL;
    ft = f;
    switch (f){
        case COLORFN_BWLINEAR:
            colorfun = linfun;
            cfn = "bw linear";
        break;
        case COLORFN_BWNEG:
            colorfun = negfun;
            cfn = "bw linear negate";
        break;
        case COLORFN_BWLOG:
            colorfun = glogfun;
            cfn = "bw log";
        break;
        case COLORFN_LOG:
            colorfun = logfun;
            cfn = "log";
        break;
        case COLORFN_SQRT:
            colorfun = sqrt;
            cfn = "sqrt";
        break;
        case COLORFN_POW:
            colorfun = powfun;
            cfn = "square";
        break;
        default: // linear
            colorfun = linfun;
            cfn = "linear";
    }
    verbose(VERBOSE_PRIMARY, _("Histogram conversion: %s"), cfn);
}

// cycle switch between palettes
static void roll_colorfun(){
    colorfn_type t = ++ft;
    if(t == COLORFN_MAX) t = COLORFN_BWLINEAR;
    change_colorfun(t);
}

/*
no omp
histo: 0.000675201s
equal: 0.000781059s
result: 0.00135899s
omp:
histo: 0.000928879s
equal: 0.0010879s
result: 0.0014689s
*/

/**
 * @brief equalize - hystogram equalization
 * @param img (i)  - input image
 */
static void equalize(cc_IMG *img){
    static double *orig_hysto = NULL; // original hystogram
    static uint8_t *eq_levls = NULL;   // levels to convert: newpix = eq_levls[oldpix]
    if(!orig_hysto) orig_hysto = MALLOC(double, 0x10000);
    else memset(orig_hysto, 0, sizeof(double)*0x10000);
    if(!eq_levls) eq_levls = MALLOC(uint8_t, 0x10000);
    else memset(eq_levls, 0, 0x10000);
    int s = img->h * img->w;
//double t0 = dtime();
    /* -- takes too long because of sync
#pragma omp parallel
{
    //printf("%d\n", omp_get_thread_num());
    size_t histogram_private[0x10000] = {0};
    #pragma omp for nowait
    for(int i = 0; i < s; ++i){
        ++histogram_private[ori[i]];
    }
    #pragma omp critical
    {
        for(int i = 0; i < 0x10000; ++i) orig_hysto[i] += histogram_private[i];
    }
}*/
    int bytes = cc_getNbytes(img);

    if(bytes == 1){
        uint8_t *data = (uint8_t*) img->data;
        for(int i = 0; i < s; ++i){
            ++orig_hysto[data[i]];
        }
    }else{
        uint16_t *data = (uint16_t*) img->data;
        for(int i = 0; i < s; ++i){
            ++orig_hysto[data[i]];
        }
    }

//WARNX("histo: %gs", dtime()-t0);
    int max = (bytes == 1) ? 0xff : 0xffff;
    double part = (double)(s + 1) / 0x100, N = 0.;
    for(int i = 0; i <= max; ++i){
        N += orig_hysto[i];
        eq_levls[i] = (uint8_t)(N/part);
    }
//WARNX("equal: %gs", dtime()-t0);
    //OMP_FOR() -- takes the same time!
    uint8_t *retn = win->rawdata;
    if(bytes == 1){
        uint8_t *data = (uint8_t*) img->data;
        for(int i = 0; i < s; ++i){
            retn[i] = eq_levls[data[i]];
        }
    }else{
        uint16_t *data = (uint16_t*) img->data;
        for(int i = 0; i < s; ++i){
            retn[i] = eq_levls[data[i]];
        }
    }
//WARNX("result: %gs", dtime()-t0);
}
/*
 no omp @ histo:
histo: 0.00269914s
stat: 0.00272393s
cuts: 0.00357103s
 omp @ histo:
histo: 0.00120497s
stat: 0.00127792s
cuts: 0.00188208s
*/

// TODO: write common function of histogram build for mkcuts and equalize!

// count image cuts as [median-sigma median+5sigma]
static void mkcuts(cc_IMG *img){
    static double orig_hysto[0x10000]; // original hystogram
    memset(orig_hysto, 0, sizeof(double)*0x10000);
    // private histograms
    static size_t *hists = NULL;
    static int hists_nthreads = 0;
    int nthreads = omp_get_max_threads();
    if(nthreads < 1) nthreads = 1;
    // grow (and cache) the per-thread histogram pool
    if(nthreads > hists_nthreads){
        size_t *newp = realloc(hists, (size_t)nthreads * 0x10000 * sizeof(size_t));
        if(newp){ hists = newp; hists_nthreads = nthreads; }
        else nthreads = 0;  // fallback: sequential
    }
    int s = img->h * img->w;
    int used = 0;
    double sum = 0., sum2 = 0.;
    int bytes = cc_getNbytes(img);
    TIMESTAMP("Make histogram @ %d threads", nthreads);
    if(nthreads > 0){
        if(bytes == 1){
            memset(hists, 0, (size_t)nthreads * 0x100 * sizeof(size_t));
            uint8_t *data = (uint8_t*) img->data;
    #pragma omp parallel reduction(+:sum, sum2) num_threads(nthreads)
    {
        int tid = omp_get_thread_num();
        #pragma omp single
            used = omp_get_num_threads();
        size_t *histogram_private = hists + (size_t)tid * 0x100;
        double sm = 0., sm2 = 0.;
        #pragma omp for nowait
        for(int i = 0; i < s; ++i){
            ++histogram_private[data[i]];
            double b = data[i];
            sm += b;
            sm2 += b*b;
        }
        sum += sm;
        sum2 += sm2;
    }
            // merge
            for(int t = 0; t < used; ++t){
                size_t *histogram_private = hists + (size_t)t * 0x100;
                for(int i = 0; i < 0x100; ++i) orig_hysto[i] += histogram_private[i];

            }
        }else{
            memset(hists, 0, (size_t)nthreads * 0x10000 * sizeof(size_t));
            uint16_t *data = (uint16_t*) img->data;
    #pragma omp parallel reduction(+:sum, sum2) num_threads(nthreads)
    {
        int tid = omp_get_thread_num();
        #pragma omp single
            used = omp_get_num_threads();
        size_t *histogram_private = hists + (size_t)tid * 0x10000;
        double sm = 0., sm2 = 0.;
        #pragma omp for nowait
        for(int i = 0; i < s; ++i){
            ++histogram_private[data[i]];
            double b = data[i];
            sm += b;
            sm2 += b*b;
        }
        sum += sm;
        sum2 += sm2;
    }
            // merge
            for(int t = 0; t < used; ++t){
                size_t *histogram_private = hists + (size_t)t * 0x10000;
                for(int i = 0; i < 0x10000; ++i) orig_hysto[i] += histogram_private[i];

            }
        }
    }else{
        if(bytes == 1){
            // 8-bit: 0x100 buckets = 800 B, stack fine
            uint8_t *data = (uint8_t*) img->data;
            for(int i = 0; i < s; ++i){
                ++orig_hysto[data[i]];
                double b = data[i];
                sum += b; sum2 += b*b;
            }
        }else{
            uint16_t *data = (uint16_t*) img->data;
            for(int i = 0; i < s; ++i){
                ++orig_hysto[data[i]];
                double b = data[i];
                sum += b; sum2 += b*b;
            }
        }
    }
    TIMESTAMP("Calculate stat");
//WARNX("histo: %gs", dtime()-t0);
    // get median level
    int counts = s/2, median = 0, max = (bytes == 1) ? 0xff : 0xffff;
    for(; median < max; ++median){
        if((counts -= orig_hysto[median]) < 0) break;
    }
    sum /= s;
    double sigma = sqrt(sum2/s - sum*sum);
    int low = median - sigma, high = median + 5.*sigma;
    if(low < 0) low = 0;
    if(high > max) high = max;
    double A = 255./(high - low);
    DBG("Got: sigma=%.1f, low=%d, high=%d, A=%g", sigma, low, high, A);
    // now we can recalculate values: new = (old - low)*A
//WARNX("stat: %gs", dtime()-t0);
// DEBUG: 2ms without OMP; 0.7ms with
    TIMESTAMP("apply cuts");
    uint8_t *retn = win->rawdata;
    if(bytes == 1){
        DBG("8 bit data");
        uint8_t *data = (uint8_t*) img->data;
        OMP_FOR()
        for(int i = 0; i < s; ++i){
            uint16_t old = data[i];
            if(old > high){ retn[i] = 255; continue; }
            else if(old < low){ retn[i] = 0; continue; }
            retn[i] = (uint8_t)(A*(old - low));
        }
    }else{
        DBG("16 bit data");
        uint16_t *data = (uint16_t*) img->data;
        OMP_FOR()
        for(int i = 0; i < s; ++i){
            uint16_t old = data[i];
            if(old > high){ retn[i] = 255; continue; }
            else if(old < low){ retn[i] = 0; continue; }
            retn[i] = (uint8_t)(A*(old - low));
        }
    }
    TIMESTAMP("Done");
//WARNX("cuts: %gs", dtime()-t0);
}

static void change_displayed_image(cc_IMG *img){
    if(!win || !img) return;
    static size_t lastN = 0;
    pthread_mutex_lock(&img->mutex);
    ssize_t delta = img->imnumber - lastN;
    TIMESTAMP("Got image #%zd", img->imnumber);
    if(delta > 0 && delta != 1) WARNX(_("Missed %zd images"), delta-1);
    lastN = img->imnumber;
    pthread_mutex_lock(&win->mutex);
    int w = img->w, h = img->h, s = w*h;
    if(!win->image || ! win->rawdata || (win->image->h != h) || (win->image->w != w)){ // realloc image & raw image to new size
        //pthread_mutex_lock(&win->mutex);
        DBG("\n\nRealloc rawdata");
        uint8_t *raw = realloc(win->image->rawdata, s*3);
        if(!raw){
            WARN("realloc()");
            LOGERR("Realloc() error");
            pthread_mutex_unlock(&win->mutex);
            pthread_mutex_unlock(&img->mutex);
            return;
        }
        win->image->rawdata = raw;
        win->image->h = h; win->image->w = w;
        raw = realloc(win->rawdata, s);
        if(!raw){
            WARN("realloc()");
            LOGERR("Realloc() error");
            pthread_mutex_unlock(&win->mutex);
            pthread_mutex_unlock(&img->mutex);
            return;
        }
        win->rawdata = raw;
        DBG("win->image changed");
        //pthread_mutex_unlock(&win->mutex);
    }
    rawimage *im = win->image;
    uint8_t *raw = win->rawdata;
    DBG("imh=%d, imw=%d, ch=%u, cw=%u", im->h, im->w, img->h, img->w);
    TIMESTAMP("level correction");
    if(imequalize){
        DBG("equalize");
        equalize(img);
    }else{
        DBG("cuts");
        mkcuts(img);
    }
    //pthread_mutex_lock(&win->mutex);
    GLubyte *dst = im->rawdata;
    TIMESTAMP("colorfun");
//double t0 = dtime();
    if(ft < COLORFN_LINEAR){ // gray
        // without OMP: 1.8ms; with OMP: 0.8ms
        OMP_FOR()
        for(int i = 0; i < s; ++i){
            GLubyte *t = &dst[i*3];
            t[0] = t[1] = t[2] = colorfun(raw[i]);
        }
    }else{
        // without OMP: 3.6ms; with OMP: 1.7ms
        OMP_FOR()
        for(int i = 0; i < s; ++i){
            gray2rgb(colorfun(raw[i] / 256.), &dst[i*3]);
        }
    }
//WARNX("Conversion time: %g", dtime()-t0);
    /*
    // mirror image around Y
    int w3 = w*3, h1 = h-1, wsz = w3*sizeof(GLubyte);
#pragma omp parallel
{
    GLubyte *b = MALLOC(GLubyte, w3);
    #pragma omp for nowait
    for(int y = 0; y < h / 2; ++y){
        memcpy(b, &im->rawdata[w3*y], wsz);
        memcpy(&im->rawdata[w3*y], &im->rawdata[w3*(h1-y)], wsz);
        memcpy(&im->rawdata[w3*(h1-y)], b, wsz);
    }
    FREE(b);
}*/
    DBG("Unlock");
    win->image->changed = 1;
    pthread_mutex_unlock(&win->mutex);
    pthread_mutex_unlock(&img->mutex);
}

void closeGL(){ // killed by external signal or ctrl+c
    if(!initialized) return;
    DBG("KILLL");
    camstop(); // cancel expositions
    if(win) win->killthread = 1;
    while(initialized && win){
        usleep(100000);
        if(initialized) killwindow(); // kill here, if `viewer` died
    }
}

/**
 * @brief viewer - main viewer process
 * @param newimage - image refresh function
 *              it shouldn't `free` it's argument!!!
 * @return 0 if all OK
 */
int viewer(imagefunc newimage){
    if(!newimage){
        WARNX(_("No image changing function defined"));
        return 1;
    }
    imageview_init();
    DBG("Create new win");
    createGLwin("ccd_capture", 1024, 1024, NULL);
    if(!win){
        WARNX(_("Can't open OpenGL window, image preview will be inaccessible"));
        return 1;
    }
    static cc_IMG *locimage = NULL;
    if(!locimage){
        locimage = cc_newimage(16, 1024, 1024);
        if(!locimage) return 1;
    }
    //double t0 = dtime();
    while(1){
        if(!win || win->killthread){ // got kill from ctrl+q
            DBG("got killthread");
            newimage((void*)-1);
            DBG("kill");
            killwindow();
            signals(0); // just run common cleaner
            return 0;
        }
        if((win->winevt & WINEVT_GETIMAGE) || !(win->winevt & WINEVT_PAUSE)){
            //DBG("CHK new image, t=%g", dtime()-t0);
            if(newimage(locimage)){
                TIMESTAMP("got image -> change");
                win->winevt &= ~WINEVT_GETIMAGE;
                change_displayed_image(locimage); // change image if refreshed
                TIMESTAMP("changed");
            }
            //DBG("Next cycle, t=%g", dtime()-t0);
        }
        if(!win->winevt){
            //DBG("No events");
            //usleep(1000);
            continue;
        }
        if(win->winevt & WINEVT_SAVEIMAGE){ // save image
            verbose(VERBOSE_PRIMARY, _("Make screenshot"));
            if(GP->outfile) GP->rewrite = TRUE;
            else if(!GP->outfileprefix){
                GP->outfileprefix = strdup("ccd_capture-screenshot");
                verbose(VERBOSE_PRIMARY, _("Set output prefix to %s"), GP->outfileprefix);
            }
            saveFITS(locimage, NULL);
            win->winevt &= ~WINEVT_SAVEIMAGE;
        }
        if(win->winevt & WINEVT_ROLLCOLORFUN){
            roll_colorfun();
            win->winevt &= ~WINEVT_ROLLCOLORFUN;
            change_displayed_image(locimage);
        }
        if(win->winevt & WINEVT_EQUALIZE){
            win->winevt &= ~WINEVT_EQUALIZE;
            imequalize = !imequalize;
            verbose(VERBOSE_PRIMARY, _("Equalization of histogram: %s"), imequalize ? N_("on") : N_("off"));
            change_displayed_image(locimage);
        }
    }
}

// getter for events.c
windowData* getWin(){ return win;}
