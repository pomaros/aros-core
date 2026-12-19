/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    egl.library test: programs on EGL at the same time.

    Start it twice at once, for example

        Run >NIL: eglprograms TERMINATE
        eglprograms

    Each instance (a program) gets EGL_DEFAULT_DISPLAY and renders with
    OpenGL ES 2 from THREADS tasks (pthreads, default 2), each with its own
    context and window, for SECONDS (default 20). Every frame creates a
    vertex buffer and a texture of a varying size, draws with both, deletes
    them before the frame is flushed, reads the centre pixel back and swaps:
    the buffers' memory is freed and reused while frames that use it are
    still in flight, and the windows present at the same time.

    The instances meet in a public semaphore (eglprograms.rendezvous, made
    by the first instance and left for the next runs) and check from
    inside:
    - each task of a program gets the program's EGLDisplay;
    - two programs get two EGLDisplays (each display has its own GL screen
      behind it, and its own GPU client);
    - an instance started with TERMINATE stops half way, destroys its
      contexts and surfaces, calls eglTerminate() and renders again on the
      initialized-again display; the other instance must go on rendering
      correct frames through and after that eglTerminate().

    Without ALONE an instance fails when no other one joins within WAIT
    seconds (default 15). Prints one line per check and ends with
    "eglprograms: PASS" (RETURN_OK) or "eglprograms: FAIL" (RETURN_FAIL).

    Template: SECONDS/N,THREADS/N,TERMINATE/S,ALONE/S,WAIT/N
*/

#include <exec/types.h>
#include <exec/memory.h>
#include <exec/semaphores.h>
#include <dos/dos.h>
#include <dos/rdargs.h>
#include <intuition/intuition.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/intuition.h>

#include <EGL/egl.h>
#include <GL/gl.h>

#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

CONST_STRPTR version = "$VER: eglprograms 1.0 (19.12.2026) AROS";

/* GL compiles shaders and Mesa recurses deeply: a large stack for the
 * main task too, which initializes the display. */
ULONG __stack = 1024 * 1024;

#define RENDEZVOUS_NAME "eglprograms.rendezvous"
#define MAX_INSTANCES   4
#define MAX_THREADS     8
#define WIN_W           128
#define WIN_H           96

/* A slot is live while its heartbeat (now_ms()) is recent: an instance
 * that crashed leaves a slot nobody waits for. */
#define HEARTBEAT_MS    5000

struct instance
{
    struct Task *task;              /* NULL: free slot */
    ULONG heartbeat;
    EGLDisplay display;             /* published once initialized */
    BOOL will_terminate;            /* started with TERMINATE */
    ULONG terminates;               /* eglTerminate() calls done */
};

struct rendezvous
{
    struct SignalSemaphore sem;
    char name[sizeof(RENDEZVOUS_NAME)];
    struct instance slot[MAX_INSTANCES];
};

static struct rendezvous *rv;
static int me = -1;

/* The program's checks. */
static int failed;

static void check(BOOL ok, const char *what)
{
    if (!ok)
        __atomic_add_fetch(&failed, 1, __ATOMIC_RELAXED);
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
}

/* GL entry points, from eglGetProcAddress(). */
static struct
{
    void (*GenBuffers)(GLsizei, GLuint *);
    void (*BindBuffer)(GLenum, GLuint);
    void (*BufferData)(GLenum, GLsizeiptr, const void *, GLenum);
    void (*BufferSubData)(GLenum, GLintptr, GLsizeiptr, const void *);
    void (*DeleteBuffers)(GLsizei, const GLuint *);
    void (*GenTextures)(GLsizei, GLuint *);
    void (*BindTexture)(GLenum, GLuint);
    void (*TexParameteri)(GLenum, GLenum, GLint);
    void (*TexImage2D)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *);
    void (*DeleteTextures)(GLsizei, const GLuint *);
    GLuint (*CreateShader)(GLenum);
    void (*ShaderSource)(GLuint, GLsizei, const GLchar *const *, const GLint *);
    void (*CompileShader)(GLuint);
    void (*GetShaderiv)(GLuint, GLenum, GLint *);
    void (*DeleteShader)(GLuint);
    GLuint (*CreateProgram)(void);
    void (*AttachShader)(GLuint, GLuint);
    void (*BindAttribLocation)(GLuint, GLuint, const GLchar *);
    void (*LinkProgram)(GLuint);
    void (*GetProgramiv)(GLuint, GLenum, GLint *);
    void (*UseProgram)(GLuint);
    void (*DeleteProgram)(GLuint);
    GLint (*GetUniformLocation)(GLuint, const GLchar *);
    void (*Uniform4f)(GLint, GLfloat, GLfloat, GLfloat, GLfloat);
    void (*Uniform1i)(GLint, GLint);
    void (*VertexAttribPointer)(GLuint, GLint, GLenum, GLboolean, GLsizei, const void *);
    void (*EnableVertexAttribArray)(GLuint);
    void (*DrawArrays)(GLenum, GLint, GLsizei);
    void (*Viewport)(GLint, GLint, GLsizei, GLsizei);
    void (*ClearColor)(GLfloat, GLfloat, GLfloat, GLfloat);
    void (*Clear)(GLbitfield);
    void (*ReadPixels)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *);
    GLenum (*GetError)(void);
} gl;

static BOOL load_gl(void)
{
    static const char *const names[] =
    {
        "glGenBuffers", "glBindBuffer", "glBufferData", "glBufferSubData", "glDeleteBuffers",
        "glGenTextures", "glBindTexture", "glTexParameteri", "glTexImage2D", "glDeleteTextures",
        "glCreateShader", "glShaderSource", "glCompileShader", "glGetShaderiv", "glDeleteShader",
        "glCreateProgram", "glAttachShader", "glBindAttribLocation", "glLinkProgram",
        "glGetProgramiv", "glUseProgram", "glDeleteProgram", "glGetUniformLocation",
        "glUniform4f", "glUniform1i", "glVertexAttribPointer", "glEnableVertexAttribArray",
        "glDrawArrays", "glViewport", "glClearColor", "glClear", "glReadPixels", "glGetError",
    };
    void **slot = (void **)&gl;
    unsigned i;

    for (i = 0; i < sizeof(names) / sizeof(names[0]); i++)
        if (!(slot[i] = (void *)eglGetProcAddress(names[i])))
        {
            printf("     no %s\n", names[i]);
            return FALSE;
        }
    return TRUE;
}

static ULONG now_ms(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (ULONG)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

/* --- The rendezvous of the instances --- */

static BOOL live(const struct instance *in)
{
    return in->task && now_ms() - in->heartbeat < HEARTBEAT_MS;
}

/* The rendezvous: the first public semaphore of that name. Instances on
 * other processors can add one each at the same moment (Forbid() holds
 * only this one); every instance takes the first in the list, which is
 * the one added first, and the others remove theirs. It is never freed:
 * nobody can tell when the last user is done with it. */
static struct rendezvous *find_rendezvous(void)
{
    struct rendezvous *r, *mine = AllocMem(sizeof(*mine), MEMF_PUBLIC | MEMF_CLEAR);

    if (!mine)
        return NULL;
    memcpy(mine->name, RENDEZVOUS_NAME, sizeof(mine->name));
    mine->sem.ss_Link.ln_Name = mine->name;
    mine->sem.ss_Link.ln_Pri = 0;
    Forbid();
    r = (struct rendezvous *)FindSemaphore((STRPTR)RENDEZVOUS_NAME);
    if (!r)
        AddSemaphore(&mine->sem);
    Permit();
    if (r)
    {
        FreeMem(mine, sizeof(*mine));
        return r;
    }
    Forbid();
    r = (struct rendezvous *)FindSemaphore((STRPTR)RENDEZVOUS_NAME);
    if (r != mine)
        RemSemaphore(&mine->sem);
    Permit();
    if (r != mine)
        FreeMem(mine, sizeof(*mine));
    return r;
}

static void beat(void)
{
    rv->slot[me].heartbeat = now_ms();
}

static BOOL join(BOOL will_terminate)
{
    struct rendezvous *r = find_rendezvous();
    int i;

    if (!r)
        return FALSE;
    ObtainSemaphore(&r->sem);
    for (i = 0; i < MAX_INSTANCES; i++)
        if (!live(&r->slot[i]))
        {
            memset(&r->slot[i], 0, sizeof(r->slot[i]));
            r->slot[i].task = FindTask(NULL);
            r->slot[i].heartbeat = now_ms();
            r->slot[i].will_terminate = will_terminate;
            me = i;
            break;
        }
    ReleaseSemaphore(&r->sem);
    rv = r;
    return me >= 0;
}

static void leave(void)
{
    if (!rv || me < 0)
        return;
    ObtainSemaphore(&rv->sem);
    memset(&rv->slot[me], 0, sizeof(rv->slot[me]));
    ReleaseSemaphore(&rv->sem);
}

/* Another live instance with a display, or -1. */
static int peer(void)
{
    int i, found = -1;

    ObtainSemaphoreShared(&rv->sem);
    for (i = 0; i < MAX_INSTANCES; i++)
        if (i != me && live(&rv->slot[i]) && rv->slot[i].display != EGL_NO_DISPLAY)
        {
            found = i;
            break;
        }
    ReleaseSemaphore(&rv->sem);
    return found;
}

/* eglTerminate() calls by the other instances so far. */
static ULONG peer_terminates(void)
{
    ULONG n = 0;
    int i;

    ObtainSemaphoreShared(&rv->sem);
    for (i = 0; i < MAX_INSTANCES; i++)
        if (i != me && rv->slot[i].task)
            n += rv->slot[i].terminates;
    ReleaseSemaphore(&rv->sem);
    return n;
}

/* --- One rendering task --- */

struct renderer
{
    pthread_t thread;
    int index;
    EGLDisplay display;             /* the program's, from main */
    ULONG seconds_ms;
    /* results */
    BOOL same_display;
    BOOL setup_ok;
    ULONG frames;
    ULONG bad_frames;
    ULONG frames_after_peer_terminate;
    char error[128];
};

static const char *vs_text =
    "attribute vec2 pos;\n"
    "void main() { gl_Position = vec4(pos, 0.0, 1.0); }\n";
static const char *fs_text =
    "precision mediump float;\n"
    "uniform vec4 color;\n"
    "uniform sampler2D tex;\n"
    "void main() { gl_FragColor = color * texture2D(tex, vec2(0.5)); }\n";

static GLuint shader(GLenum type, const char *text)
{
    GLuint s = gl.CreateShader(type);
    GLint ok = 0;

    gl.ShaderSource(s, 1, &text, NULL);
    gl.CompileShader(s);
    gl.GetShaderiv(s, GL_COMPILE_STATUS, &ok);
    return ok ? s : 0;
}

/* White texels for the textures (128 x 128 at most). */
static GLubyte white[128 * 128 * 4];

static void *render(void *arg)
{
    static const EGLint config_attrs[] =
    {
        EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
        EGL_NONE
    };
    static const EGLint context_attrs[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    static const GLfloat triangle[] = { -1.0f, -1.0f, 3.0f, -1.0f, -1.0f, 3.0f };
    struct renderer *r = arg;
    EGLDisplay display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    EGLConfig config;
    EGLint count = 0;
    EGLContext context = EGL_NO_CONTEXT;
    EGLSurface surface = EGL_NO_SURFACE;
    struct Window *win = NULL;
    GLuint vs = 0, fs = 0, program = 0;
    GLint u_color, u_tex;
    ULONG end;
    char title[48];

    r->same_display = display == r->display;
    if (!r->same_display)
    {
        snprintf(r->error, sizeof(r->error), "eglGetDisplay gave %p, the program has %p",
            display, r->display);
        return NULL;
    }
    if (!eglBindAPI(EGL_OPENGL_ES_API) ||
        !eglChooseConfig(display, config_attrs, &config, 1, &count) || count != 1)
    {
        snprintf(r->error, sizeof(r->error), "no ES2 window configuration (0x%x)", eglGetError());
        return NULL;
    }
    snprintf(title, sizeof(title), "eglprograms %d.%d", me, r->index);
    win = OpenWindowTags(NULL,
        WA_Title,        (IPTR)title,
        WA_Left,         20 + (me * MAX_THREADS + r->index) % 6 * 160,
        WA_Top,          40 + (me * MAX_THREADS + r->index) / 6 * 140,
        WA_InnerWidth,   WIN_W,
        WA_InnerHeight,  WIN_H,
        WA_DragBar,      TRUE,
        WA_DepthGadget,  TRUE,
        WA_SmartRefresh, TRUE,
        WA_Activate,     FALSE,
        TAG_DONE);
    if (!win)
    {
        snprintf(r->error, sizeof(r->error), "no window");
        goto out;
    }
    context = eglCreateContext(display, config, EGL_NO_CONTEXT, context_attrs);
    surface = eglCreateWindowSurface(display, config, (EGLNativeWindowType)win, NULL);
    if (context == EGL_NO_CONTEXT || surface == EGL_NO_SURFACE ||
        !eglMakeCurrent(display, surface, surface, context))
    {
        snprintf(r->error, sizeof(r->error), "context/surface/current failed (0x%x)", eglGetError());
        goto out;
    }
    vs = shader(GL_VERTEX_SHADER, vs_text);
    fs = shader(GL_FRAGMENT_SHADER, fs_text);
    program = gl.CreateProgram();
    if (vs && fs)
    {
        GLint linked = 0;

        gl.AttachShader(program, vs);
        gl.AttachShader(program, fs);
        gl.BindAttribLocation(program, 0, "pos");
        gl.LinkProgram(program);
        gl.GetProgramiv(program, GL_LINK_STATUS, &linked);
        if (!linked)
            program = 0;
    }
    if (!program)
    {
        snprintf(r->error, sizeof(r->error), "shaders did not compile or link");
        goto out;
    }
    gl.UseProgram(program);
    u_color = gl.GetUniformLocation(program, "color");
    u_tex = gl.GetUniformLocation(program, "tex");
    gl.Uniform1i(u_tex, 0);
    gl.Viewport(0, 0, WIN_W, WIN_H);
    r->setup_ok = TRUE;

    end = now_ms() + r->seconds_ms;
    while ((LONG)(end - now_ms()) > 0)
    {
        ULONG n = r->frames++;
        GLubyte want[3] = { (GLubyte)(n * 53 + 40 * r->index), (GLubyte)(n * 97 + me * 70),
                            (GLubyte)(n * 29 + 128) };
        GLubyte px[4] = { 0, 0, 0, 0 };
        GLsizei tex_size = 16 << (n % 4);
        GLsizeiptr buf_size = 4096 * (1 + n % 64);
        BOOL peer_gone = peer_terminates() > 0;
        GLuint buffer, texture;
        GLenum err;
        BOOL good;

        beat();
        gl.ClearColor(0.0f, 0.0f, 0.0f, 1.0f);
        gl.Clear(GL_COLOR_BUFFER_BIT);
        /* A buffer and a texture for this frame only, deleted before the
         * frame is flushed: their memory goes back while the frame that
         * uses it is in flight. */
        gl.GenBuffers(1, &buffer);
        gl.BindBuffer(GL_ARRAY_BUFFER, buffer);
        gl.BufferData(GL_ARRAY_BUFFER, buf_size, NULL, GL_STREAM_DRAW);
        gl.BufferSubData(GL_ARRAY_BUFFER, 0, sizeof(triangle), triangle);
        gl.VertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, NULL);
        gl.EnableVertexAttribArray(0);
        gl.GenTextures(1, &texture);
        gl.BindTexture(GL_TEXTURE_2D, texture);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, tex_size, tex_size, 0, GL_RGBA,
            GL_UNSIGNED_BYTE, white);
        gl.Uniform4f(u_color, want[0] / 255.0f, want[1] / 255.0f, want[2] / 255.0f, 1.0f);
        gl.DrawArrays(GL_TRIANGLES, 0, 3);
        gl.DeleteTextures(1, &texture);
        gl.BindBuffer(GL_ARRAY_BUFFER, 0);
        gl.DeleteBuffers(1, &buffer);

        gl.ReadPixels(WIN_W / 2, WIN_H / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
        err = gl.GetError();
        good = err == GL_NO_ERROR &&
            px[0] >= want[0] - 2 && px[0] <= want[0] + 2 &&
            px[1] >= want[1] - 2 && px[1] <= want[1] + 2 &&
            px[2] >= want[2] - 2 && px[2] <= want[2] + 2;
        if (!eglSwapBuffers(display, surface))
            good = FALSE;
        if (!good)
        {
            if (r->bad_frames++ == 0)
                snprintf(r->error, sizeof(r->error),
                    "frame %lu: pixel %u,%u,%u want %u,%u,%u, GL 0x%x, EGL 0x%x",
                    (unsigned long)n, px[0], px[1], px[2], want[0], want[1], want[2],
                    (unsigned)err, eglGetError());
        }
        else if (peer_gone)
            r->frames_after_peer_terminate++;
    }

out:
    if (display != EGL_NO_DISPLAY)
    {
        /* The program and shaders go with the context. */
        eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (surface != EGL_NO_SURFACE)
            eglDestroySurface(display, surface);
        if (context != EGL_NO_CONTEXT)
            eglDestroyContext(display, context);
        eglReleaseThread();
    }
    if (win)
        CloseWindow(win);
    return NULL;
}

/* THREADS renderers for MS milliseconds; FALSE when a check failed. */
static BOOL run_phase(EGLDisplay display, int threads, ULONG ms, const char *phase,
    ULONG *after_peer_terminate)
{
    struct renderer r[MAX_THREADS];
    pthread_attr_t attr;
    char what[192];
    int i, started = 0;
    BOOL ok = TRUE;

    memset(r, 0, sizeof(r));
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 1024 * 1024);
    for (i = 0; i < threads; i++)
    {
        r[i].index = i;
        r[i].display = display;
        r[i].seconds_ms = ms;
        if (pthread_create(&r[i].thread, &attr, render, &r[i]) == 0)
            started++;
        else
            break;
    }
    pthread_attr_destroy(&attr);
    snprintf(what, sizeof(what), "%s: %d of %d rendering tasks started", phase, started, threads);
    check(started == threads, what);
    for (i = 0; i < started; i++)
        pthread_join(r[i].thread, NULL);

    for (i = 0; i < started; i++)
    {
        snprintf(what, sizeof(what), "%s: task %d has the program's EGLDisplay%s%s", phase, i,
            r[i].same_display ? "" : ": ", r[i].same_display ? "" : r[i].error);
        check(r[i].same_display, what);
        if (!r[i].same_display)
        {
            ok = FALSE;
            continue;
        }
        snprintf(what, sizeof(what), "%s: task %d set up%s%s", phase, i,
            r[i].setup_ok ? "" : ": ", r[i].setup_ok ? "" : r[i].error);
        check(r[i].setup_ok, what);
        snprintf(what, sizeof(what), "%s: task %d, %lu frames, %lu wrong%s%s", phase, i,
            (unsigned long)r[i].frames, (unsigned long)r[i].bad_frames,
            r[i].bad_frames ? ": " : "", r[i].bad_frames ? r[i].error : "");
        check(r[i].setup_ok && r[i].frames >= 10 && r[i].bad_frames == 0, what);
        if (!r[i].setup_ok || r[i].frames < 10 || r[i].bad_frames)
            ok = FALSE;
        *after_peer_terminate += r[i].frames_after_peer_terminate;
    }
    return ok && started == threads;
}

int main(void)
{
    IPTR args[5] = { 0, 0, 0, 0, 0 };
    struct RDArgs *rda;
    ULONG seconds = 20, wait = 15, after_peer_terminate = 0;
    int threads = 2, p = -1;
    BOOL terminate, alone, peer_will_terminate = FALSE;
    EGLDisplay display = EGL_NO_DISPLAY;
    char what[160];

    rda = ReadArgs((CONST_STRPTR)"SECONDS/N,THREADS/N,TERMINATE/S,ALONE/S,WAIT/N", args, NULL);
    if (!rda)
    {
        PrintFault(IoErr(), (CONST_STRPTR)"eglprograms");
        return RETURN_FAIL;
    }
    if (args[0])
        seconds = *(ULONG *)args[0];
    if (args[1])
        threads = *(ULONG *)args[1];
    terminate = args[2] != 0;
    alone = args[3] != 0;
    if (args[4])
        wait = *(ULONG *)args[4];
    FreeArgs(rda);
    if (seconds < 4)
        seconds = 4;
    if (threads < 1)
        threads = 1;
    if (threads > MAX_THREADS)
        threads = MAX_THREADS;
    memset(white, 0xff, sizeof(white));

    check(join(terminate), "joined " RENDEZVOUS_NAME);
    if (failed)
        goto done;

    display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    check(display != EGL_NO_DISPLAY && eglInitialize(display, NULL, NULL), "eglInitialize");
    check(!failed && load_gl(), "eglGetProcAddress: the OpenGL ES 2 functions");
    if (failed)
        goto done;
    printf("     instance %d, EGLDisplay %p\n", me, display);

    ObtainSemaphore(&rv->sem);
    rv->slot[me].display = display;
    beat();
    ReleaseSemaphore(&rv->sem);

    if (!alone)
    {
        ULONG until = now_ms() + wait * 1000;

        while ((p = peer()) < 0 && (LONG)(until - now_ms()) > 0)
        {
            beat();
            Delay(5);
        }
        snprintf(what, sizeof(what), "another instance within %lu s", (unsigned long)wait);
        check(p >= 0, what);
        if (p >= 0)
        {
            EGLDisplay theirs;

            ObtainSemaphoreShared(&rv->sem);
            theirs = rv->slot[p].display;
            peer_will_terminate = rv->slot[p].will_terminate;
            ReleaseSemaphore(&rv->sem);
            snprintf(what, sizeof(what), "instance %d has another EGLDisplay (%p, ours %p)",
                p, theirs, display);
            check(theirs != display, what);
        }
        if (failed)
            goto done;
    }

    if (!terminate)
        run_phase(display, threads, seconds * 1000, "run", &after_peer_terminate);
    else
    {
        ULONG half = seconds * 500;
        EGLDisplay again;

        run_phase(display, threads, half, "before eglTerminate", &after_peer_terminate);
        check(eglTerminate(display), "eglTerminate");
        ObtainSemaphore(&rv->sem);
        rv->slot[me].terminates++;
        ReleaseSemaphore(&rv->sem);
        again = eglGetDisplay(EGL_DEFAULT_DISPLAY);
        check(again == display, "the same EGLDisplay after eglTerminate");
        check(eglInitialize(display, NULL, NULL), "eglInitialize again");
        if (!failed)
            run_phase(display, threads, seconds * 1000 - half, "after eglTerminate",
                &after_peer_terminate);
    }

    /* Our display still answers, whatever the others did with theirs. */
    check(eglQueryString(display, EGL_VERSION) != NULL, "eglQueryString on our display at the end");

    /* Only frames drawn once the other instance's count had gone up are
     * counted: it may have finished and left since. */
    if (p >= 0 && peer_will_terminate)
    {
        snprintf(what, sizeof(what),
            "%lu good frames of ours after the other instance's eglTerminate (10 needed)",
            (unsigned long)after_peer_terminate);
        check(after_peer_terminate >= 10, what);
    }

done:
    if (display != EGL_NO_DISPLAY)
        eglTerminate(display);
    leave();
    printf("eglprograms: %s\n", failed ? "FAIL" : "PASS");
    return failed ? RETURN_FAIL : RETURN_OK;
}
