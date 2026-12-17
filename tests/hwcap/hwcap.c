/* hwcap — black-box hardware capability probe for MWV207 (GL 4.0 core, GLX)
 * 用法: hwcap limits | layers | dualsrc | mrt | texsize | msaa | ssbo | tess
 * 判据全部是行为（像素/查询/错误码），不读寄存器。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <GL/glx.h>

#ifndef GL_MAX_FRAMEBUFFER_LAYERS
#define GL_MAX_FRAMEBUFFER_LAYERS 0x9317
#endif
#ifndef GL_MAX_PATCH_VERTICES
#define GL_MAX_PATCH_VERTICES 0x90FD
#endif
#ifndef GL_MAX_TESS_GEN_LEVEL
#define GL_MAX_TESS_GEN_LEVEL 0x8E7E
#endif
#ifndef GL_MAX_SHADER_STORAGE_BLOCK_SIZE
#define GL_MAX_SHADER_STORAGE_BLOCK_SIZE 0x90DE
#endif
#ifndef GL_MAX_SHADER_STORAGE_BUFFER_BINDINGS
#define GL_MAX_SHADER_STORAGE_BUFFER_BINDINGS 0x90DD
#endif
#ifndef GL_MAX_COMPUTE_WORK_GROUP_INVOCATIONS
#define GL_MAX_COMPUTE_WORK_GROUP_INVOCATIONS 0x90EB
#endif
#ifndef GL_TEXTURE_2D_ARRAY
#define GL_TEXTURE_2D_ARRAY 0x8C1A
#endif
#ifndef GL_GEOMETRY_SHADER
#define GL_GEOMETRY_SHADER 0x8DD9
#endif
#ifndef GL_FRAMEBUFFER
#define GL_FRAMEBUFFER 0x8D40
#endif
#ifndef GL_COLOR_ATTACHMENT0
#define GL_COLOR_ATTACHMENT0 0x8CE0
#endif

typedef GLXContext (*CREATECTX)(Display*, GLXFBConfig, GLXContext, Bool, const int*);
typedef void (*PFNGLBINDFRAGDATALOCATIONINDEXED)(GLuint, GLuint, GLuint, const char*);
typedef void (*PFNGLDRAWBUFFERS)(GLsizei, const GLenum*);

/* ---- GL 4.x 函数指针（避免依赖头文件声明） ---- */
static void (*pGenFramebuffers)(GLsizei, GLuint*);
static void (*pBindFramebuffer)(GLenum, GLuint);
static void (*pFramebufferTexture)(GLenum, GLenum, GLuint, GLint);
static void (*pGenTextures)(GLsizei, GLuint*);
static void (*pBindTexture)(GLenum, GLuint);
static void (*pTexStorage2D)(GLenum, GLsizei, GLenum, GLsizei, GLsizei);
static void (*pTexStorage3D)(GLenum, GLsizei, GLenum, GLsizei, GLsizei, GLsizei);
static void (*pTexImage3D)(GLenum, GLint, GLint, GLsizei, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*);
static void (*pGetTexImage)(GLenum, GLint, GLenum, GLenum, void*);
static void (*pDispatchCompute)(GLuint,GLuint,GLuint);
static void (*pMemoryBarrier)(GLbitfield);
static GLuint (*pCreateShader)(GLenum);
static void (*pShaderSource)(GLuint, GLsizei, const char**, const GLint*);
static void (*pCompileShader)(GLuint);
static void (*pGetShaderiv)(GLuint, GLenum, GLint*);
static void (*pGetShaderInfoLog)(GLuint, GLsizei, GLsizei*, char*);
static GLuint (*pCreateProgram)(void);
static void (*pAttachShader)(GLuint, GLuint);
static void (*pLinkProgram)(GLuint);
static void (*pGetProgramiv)(GLuint, GLenum, GLint*);
static void (*pGetProgramInfoLog)(GLuint, GLsizei, GLsizei*, char*);
static void (*pUseProgram)(GLuint);
static GLint (*pGetUniformLocation)(GLuint, const char*);
static void (*pUniform1i)(GLint, GLint);
static void (*pGenVertexArrays)(GLsizei, GLuint*);
static void (*pBindVertexArray)(GLuint);
static PFNGLDRAWBUFFERS pDrawBuffers;
static PFNGLBINDFRAGDATALOCATIONINDEXED pBindFragDataLocationIndexed;

#define LOAD(t,n) do { *(void**)&n = (void*)glXGetProcAddressARB((const GLubyte*)#t); if(!n){fprintf(stderr,"缺函数 %s\n",#t);return 2;} } while(0)

static Display *dpy; static GLXContext ctx;

static int init(void)
{
    dpy = XOpenDisplay(NULL);
    if (!dpy) { fprintf(stderr, "无法打开 DISPLAY\n"); return 2; }
    int fbatt[] = { GLX_X_RENDERABLE, True, GLX_DRAWABLE_TYPE, GLX_WINDOW_BIT,
                    GLX_RENDER_TYPE, GLX_RGBA_BIT, GLX_RED_SIZE, 8, GLX_GREEN_SIZE, 8,
                    GLX_BLUE_SIZE, 8, GLX_ALPHA_SIZE, 8, None };
    int n = 0;
    GLXFBConfig *cfgs = glXChooseFBConfig(dpy, DefaultScreen(dpy), fbatt, &n);
    if (!cfgs || !n) { fprintf(stderr, "无 FBConfig\n"); return 2; }
    CREATECTX create = (CREATECTX)glXGetProcAddressARB((const GLubyte*)"glXCreateContextAttribsARB");
    int catt[] = { GLX_CONTEXT_MAJOR_VERSION_ARB, 4, GLX_CONTEXT_MINOR_VERSION_ARB, 0,
                   GLX_CONTEXT_PROFILE_MASK_ARB, GLX_CONTEXT_CORE_PROFILE_BIT_ARB, None };
    ctx = create ? create(dpy, cfgs[0], NULL, True, catt) : NULL;
    if (!ctx) { fprintf(stderr, "无法创建 GL 4.0 core 上下文\n"); return 2; }
    if (!glXMakeCurrent(dpy, None, ctx)) { fprintf(stderr, "MakeCurrent 失败\n"); return 2; }

    LOAD(glGenFramebuffers, pGenFramebuffers);
    LOAD(glBindFramebuffer, pBindFramebuffer);
    LOAD(glFramebufferTexture, pFramebufferTexture);
    LOAD(glGenTextures, pGenTextures);
    LOAD(glBindTexture, pBindTexture);
    LOAD(glTexStorage2D, pTexStorage2D);
    LOAD(glTexStorage3D, pTexStorage3D);
    LOAD(glTexImage3D, pTexImage3D);
    LOAD(glGetTexImage, pGetTexImage);
    LOAD(glDispatchCompute, pDispatchCompute);
    LOAD(glMemoryBarrier, pMemoryBarrier);
    LOAD(glCreateShader, pCreateShader);
    LOAD(glShaderSource, pShaderSource);
    LOAD(glCompileShader, pCompileShader);
    LOAD(glGetShaderiv, pGetShaderiv);
    LOAD(glGetShaderInfoLog, pGetShaderInfoLog);
    LOAD(glCreateProgram, pCreateProgram);
    LOAD(glAttachShader, pAttachShader);
    LOAD(glLinkProgram, pLinkProgram);
    LOAD(glGetProgramiv, pGetProgramiv);
    LOAD(glGetProgramInfoLog, pGetProgramInfoLog);
    LOAD(glUseProgram, pUseProgram);
    LOAD(glGetUniformLocation, pGetUniformLocation);
    LOAD(glUniform1i, pUniform1i);
    LOAD(glGenVertexArrays, pGenVertexArrays);
    LOAD(glBindVertexArray, pBindVertexArray);
    pDrawBuffers = (PFNGLDRAWBUFFERS)glXGetProcAddressARB((const GLubyte*)"glDrawBuffers");
    pBindFragDataLocationIndexed = (PFNGLBINDFRAGDATALOCATIONINDEXED)
        glXGetProcAddressARB((const GLubyte*)"glBindFragDataLocationIndexed");
    return 0;
}

static GLuint mkshader(GLenum type, const char *src)
{
    GLuint s = pCreateShader(type);
    pShaderSource(s, 1, &src, NULL);
    pCompileShader(s);
    GLint ok = 0; pGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) { char log[4096]; GLsizei l = 0; pGetShaderInfoLog(s, sizeof log, &l, log);
        fprintf(stderr, "着色器编译失败(type=0x%x):\n%s\n", type, log); return 0; }
    return s;
}

static GLuint mkprog(const char *vs, const char *gs, const char *fs)
{
    GLuint v = mkshader(GL_VERTEX_SHADER, vs); if (!v) return 0;
    GLuint g = 0;
    if (gs) { g = mkshader(GL_GEOMETRY_SHADER, gs); if (!g) return 0; }
    GLuint f = mkshader(GL_FRAGMENT_SHADER, fs); if (!f) return 0;
    GLuint p = pCreateProgram();
    pAttachShader(p, v); if (g) pAttachShader(p, g); pAttachShader(p, f);
    pLinkProgram(p);
    GLint ok = 0; pGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) { char log[4096]; GLsizei l = 0; pGetProgramInfoLog(p, sizeof log, &l, log);
        fprintf(stderr, "链接失败:\n%s\n", log); return 0; }
    return p;
}

static GLuint g_vbo;

/* core profile 必须走 VBO */
static void bind_attrs(const void *data, size_t bytes, int ncomp)
{
    if (!g_vbo) glGenBuffers(1, &g_vbo);
    glBindBuffer(GL_ARRAY_BUFFER, g_vbo);
    glBufferData(GL_ARRAY_BUFFER, bytes, data, GL_STREAM_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, ncomp, GL_FLOAT, GL_FALSE, 0, 0);
}

static void quad(GLfloat x0, GLfloat y0, GLfloat x1, GLfloat y1)
{
    GLfloat v[] = { x0,y0, x1,y0, x0,y1, x1,y1 };
    bind_attrs(v, sizeof v, 2);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

/* ---------------- limits ---------------- */
static void do_limits(void)
{
    const char *ver = (const char*)glGetString(GL_VERSION);
    const char *ren = (const char*)glGetString(GL_RENDERER);
    printf("GL_VERSION   : %s\nGL_RENDERER  : %s\n", ver, ren);
    struct { const char *n; GLenum e; } q[] = {
        {"MAX_FRAMEBUFFER_LAYERS", GL_MAX_FRAMEBUFFER_LAYERS},
        {"MAX_ARRAY_TEXTURE_LAYERS", GL_MAX_ARRAY_TEXTURE_LAYERS},
        {"MAX_DRAW_BUFFERS", GL_MAX_DRAW_BUFFERS},
        {"MAX_COLOR_ATTACHMENTS", GL_MAX_COLOR_ATTACHMENTS},
        {"MAX_SAMPLES", GL_MAX_SAMPLES},
        {"MAX_TEXTURE_SIZE", GL_MAX_TEXTURE_SIZE},
        {"MAX_3D_TEXTURE_SIZE", GL_MAX_3D_TEXTURE_SIZE},
        {"MAX_CUBE_MAP_TEXTURE_SIZE", GL_MAX_CUBE_MAP_TEXTURE_SIZE},
        {"MAX_RENDERBUFFER_SIZE", GL_MAX_RENDERBUFFER_SIZE},
        {"MAX_VERTEX_ATTRIBS", GL_MAX_VERTEX_ATTRIBS},
        {"MAX_PATCH_VERTICES", GL_MAX_PATCH_VERTICES},
        {"MAX_TESS_GEN_LEVEL", GL_MAX_TESS_GEN_LEVEL},
        {"MAX_SHADER_STORAGE_BUFFER_BINDINGS", GL_MAX_SHADER_STORAGE_BUFFER_BINDINGS},
        {"MAX_UNIFORM_BUFFER_BINDINGS", GL_MAX_UNIFORM_BUFFER_BINDINGS},
        {"MAX_COMPUTE_WORK_GROUP_INVOCATIONS", GL_MAX_COMPUTE_WORK_GROUP_INVOCATIONS},
        {"MAX_TEXTURE_IMAGE_UNITS", GL_MAX_TEXTURE_IMAGE_UNITS},
        {"MAX_DUAL_SOURCE_DRAW_BUFFERS", GL_MAX_DUAL_SOURCE_DRAW_BUFFERS},
        {"MAX_ELEMENT_INDEX", GL_MAX_ELEMENT_INDEX},
    };
    GLint gmajor = 0, gminor = 0;
    glGetIntegerv(GL_MAJOR_VERSION, &gmajor);
    glGetIntegerv(GL_MINOR_VERSION, &gminor);
    for (unsigned i = 0; i < sizeof(q)/sizeof(q[0]); i++) {
        GLint v = -1; glGetIntegerv(q[i].e, &v);
        printf("%-38s = %d%s\n", q[i].n, v, (v < 0) ? "  (查询无效)" : "");
    }
    /* GL_MAX_VIEWPORTS 是 4.1 才有的枚举，4.0 上下文查它会触发 Mesa 的 error 打印 */
    if (gmajor > 4 || (gmajor == 4 && gminor >= 1)) {
        GLint vp = -1; glGetIntegerv(0x825B, &vp);
        printf("%-38s = %d\n", "MAX_VIEWPORTS", vp);
    } else {
        printf("%-38s = %s\n", "MAX_VIEWPORTS", "n/a (需 GL 4.1)");
    }
    GLint64 v64 = 0;
    glGetInteger64v(GL_MAX_SHADER_STORAGE_BLOCK_SIZE, &v64);
    printf("%-38s = %lld\n", "MAX_SHADER_STORAGE_BLOCK_SIZE", (long long)v64);
    GLint msl = 0; glGetIntegerv(GL_MAX_SHADER_STORAGE_BLOCK_SIZE, &msl);
    printf("%-38s = %d\n", "MAX_SHADER_STORAGE_BLOCK_SIZE(int)", msl);
    while (glGetError()) {}
}

/* ---------------- layers ---------------- */
static const char *VS_LAYER =
    "#version 330 core\n"
    "layout(location=0) in vec2 pos;\n"
    "flat out int idx;\n"
    "void main(){ idx = gl_VertexID/3; gl_Position = vec4(pos,0.0,1.0); }\n";
static const char *GS_LAYER =
    "#version 330 core\n"
    "layout(triangles) in;\n"
    "layout(triangle_strip, max_vertices=3) out;\n"
    "flat in int idx[];\n"
    "flat out int oidx;\n"
    "void main(){\n"
    "  for(int i=0;i<3;i++){ gl_Position = gl_in[i].gl_Position; gl_Layer = idx[0]; oidx = idx[0]; EmitVertex(); }\n"
    "  EndPrimitive();\n"
    "}\n";
static const char *FS_LAYER =
    "#version 330 core\n"
    "flat in int oidx;\n"
    "out vec4 col;\n"
    "void main(){ col = vec4(float(oidx & 0xff)/255.0, float((oidx>>8)&0xff)/255.0, 0.5, 1.0); }\n";

static int try_layers(int N, int verbose)
{
    GLuint tex = 0, fbo = 0, vao = 0;
    pGenTextures(1, &tex); pBindTexture(GL_TEXTURE_2D_ARRAY, tex);
    pTexStorage3D(GL_TEXTURE_2D_ARRAY, 1, GL_RGBA8, 8, 8, N);
    GLenum e = glGetError();
    if (e) { if (verbose) printf("  N=%-5d glTexStorage3D 失败 glErr=0x%x\n", N, e);
             glDeleteTextures(1, &tex); while (glGetError()) {} return 0; }
    pGenFramebuffers(1, &fbo); pBindFramebuffer(GL_FRAMEBUFFER, fbo);
    pFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, tex, 0);
    GLenum st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    if (st != GL_FRAMEBUFFER_COMPLETE) {
        if (verbose) printf("  N=%-5d FBO 不完整 status=0x%x\n", N, st);
        pBindFramebuffer(GL_FRAMEBUFFER, 0); pGenFramebuffers(0,0);
        glDeleteFramebuffers(1, &fbo); glDeleteTextures(1, &tex); return 0;
    }
    GLenum db[1] = { GL_COLOR_ATTACHMENT0 }; pDrawBuffers(1, db);
    glViewport(0, 0, 8, 8);
    glDisable(GL_BLEND); glDisable(GL_DEPTH_TEST);
    glClearColor(0, 0, 0, 0); glClear(GL_COLOR_BUFFER_BIT);

    GLuint p = mkprog(VS_LAYER, GS_LAYER, FS_LAYER);
    if (!p) { printf("  N=%-5d 程序创建失败（GS 不可用？）\n", N); return 0; }
    pUseProgram(p);
    pGenVertexArrays(1, &vao); pBindVertexArray(vao);
    GLfloat *v = malloc(sizeof(GLfloat) * 6 * N);
    for (int i = 0; i < N; i++) {  /* 每层一个全屏三角形，保证覆盖判据点 */
        v[i*6+0] = -1; v[i*6+1] = -1;
        v[i*6+2] =  3; v[i*6+3] = -1;
        v[i*6+4] = -1; v[i*6+5] =  3;
    }
    bind_attrs(v, sizeof(GLfloat) * 6 * (size_t)N, 2);
    glDrawArrays(GL_TRIANGLES, 0, 3 * N);
    glFinish();
    e = glGetError();
    unsigned char *buf = malloc(8 * 8 * 4 * (size_t)N);
    pGetTexImage(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA, GL_UNSIGNED_BYTE, buf);
    int bad = 0, first_bad = -1;
    for (int i = 0; i < N; i++) {
        unsigned char *px = buf + (size_t)i * 8 * 8 * 4 + (size_t)(4*8+4)*4;
        int r = i & 0xff, g = (i >> 8) & 0xff;
        if (px[0] != r || px[1] != g || px[2] != 128) { if (first_bad < 0) first_bad = i; bad++; }
    }
    int ok = (e == 0) && (bad == 0);
    if (verbose || !ok)
        printf("  N=%-5d %s  glErr=0x%x 坏层=%d/%d%s\n", N, ok ? "PASS" : "FAIL", e, bad, N,
               first_bad >= 0 ? "" : "");
    if (verbose && N <= 4) {
        for (int i = 0; i < N; i++) {
            unsigned char *ct = buf + (size_t)i*8*8*4 + (size_t)(4*8+4)*4;
            printf("        层%d: 中心(%3d,%3d,%3d) 期望(%3d,%3d,128)\n", i,
                   ct[0],ct[1],ct[2], i & 0xff, (i>>8)&0xff);
        }
    }
    if (!ok && first_bad >= 0 && verbose) {
        unsigned char *px = buf + (size_t)first_bad * 8 * 8 * 4;
        printf("        首坏层 %d: 得到(%d,%d,%d) 期望(%d,%d,128)\n",
               first_bad, px[0], px[1], px[2], first_bad & 0xff, (first_bad >> 8) & 0xff);
    }
    if (getenv("MWV207_NOCLEAN")) { fflush(stdout); _exit(0); }
    free(buf); free(v);
    glDeleteProgram(p); glDeleteVertexArrays(1, &vao);
    glDeleteFramebuffers(1, &fbo); pBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteTextures(1, &tex);
    while (glGetError()) {}
    return ok;
}

static void do_layers(void)
{
    GLint maxl = 0; glGetIntegerv(GL_MAX_FRAMEBUFFER_LAYERS, &maxl);
    printf("GL_MAX_FRAMEBUFFER_LAYERS = %d\n", maxl);
    int cand[] = {2,4,8,16,32,64,128,256,512,1024,2048,4096,8192};
    int best = 0;
    for (unsigned i = 0; i < sizeof(cand)/sizeof(cand[0]); i++) {
        if (maxl > 0 && cand[i] > maxl) { printf("  N=%-5d 跳过(超过报告上限)\n", cand[i]); break; }
        if (try_layers(cand[i], 1)) best = cand[i]; else break;
    }
    printf("RESULT layers: 可用层数最大值 = %d\n", best);
}


/* --- 变体：每层一次 draw call，用 uniform 指定层号（区分 GS 每图元层号 vs 硬件层寻址） --- */
static const char *VS_QU =
    "#version 330 core\n"
    "layout(location=0) in vec2 pos;\n"
    "void main(){ gl_Position = vec4(pos,0.0,1.0); }\n";
static const char *GS_LAYER_U =
    "#version 330 core\n"
    "layout(triangles) in;\n"
    "layout(triangle_strip, max_vertices=3) out;\n"
    "uniform int uLayer;\n"
    "void main(){\n"
    "  for(int i=0;i<3;i++){ gl_Position = gl_in[i].gl_Position; gl_Layer = uLayer; EmitVertex(); }\n"
    "  EndPrimitive();\n"
    "}\n";
static const char *FS_LAYER_U =
    "#version 330 core\n"
    "uniform int uIdx;\n"
    "out vec4 col;\n"
    "void main(){ col = vec4(float(uIdx & 0xff)/255.0, float((uIdx>>8)&0xff)/255.0, 0.5, 1.0); }\n";

static void do_layers_draw(int N)
{
    GLuint tex = 0, fbo = 0, vao = 0;
    pGenTextures(1, &tex); pBindTexture(GL_TEXTURE_2D_ARRAY, tex);
    pTexStorage3D(GL_TEXTURE_2D_ARRAY, 1, GL_RGBA8, 8, 8, N);
    pGenFramebuffers(1, &fbo); pBindFramebuffer(GL_FRAMEBUFFER, fbo);
    pFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, tex, 0);
    GLenum db[1] = { GL_COLOR_ATTACHMENT0 }; pDrawBuffers(1, db);
    printf("FBO status=0x%x (N=%d)\n", glCheckFramebufferStatus(GL_FRAMEBUFFER), N);
    glViewport(0,0,8,8); glDisable(GL_BLEND); glDisable(GL_DEPTH_TEST);
    glClearColor(0,0,0,0); glClear(GL_COLOR_BUFFER_BIT);
    GLuint p = mkprog(VS_QU, GS_LAYER_U, FS_LAYER_U);
    if (!p) { printf("程序失败\n"); return; }
    pUseProgram(p);
    GLint lu = pGetUniformLocation(p, "uLayer"), li = pGetUniformLocation(p, "uIdx");
    pGenVertexArrays(1, &vao); pBindVertexArray(vao);
    GLfloat v[] = { -1,-1, 1,-1, 0,1 };
    bind_attrs(v, sizeof v, 2);
    for (int i = 0; i < N; i++) {
        pUniform1i(lu, i); pUniform1i(li, i);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }
    glFinish();
    GLenum e = glGetError();
    unsigned char *buf = malloc(8*8*4*(size_t)N);
    pGetTexImage(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA, GL_UNSIGNED_BYTE, buf);
    int bad = 0;
    for (int i = 0; i < N; i++) {
        unsigned char *px = buf + (size_t)i*8*8*4 + (size_t)(4*8+4)*4; /* 中心(4,4) */
        int er = i & 0xff, eg = (i>>8)&0xff;
        int good = (px[0]==er && px[1]==eg && px[2]==128);
        printf("  层%-2d 中心像素(%3d,%3d,%3d) 期望(%3d,%3d,128) %s\n", i, px[0],px[1],px[2], er,eg, good?"OK":"空/错");
        if (!good) bad++;
    }
    printf("RESULT layers_draw: %s (坏层 %d/%d, glErr=0x%x)\n", bad?"有失败层":"全部正确", bad, N, e);
    free(buf); glDeleteProgram(p); glDeleteVertexArrays(1,&vao);
    glDeleteFramebuffers(1,&fbo); glDeleteTextures(1,&tex);
    while (glGetError()) {}
}


static void do_compute(void)
{
    const char *cs =
        "#version 310 es\n"
        "layout(local_size_x=64) in;\n"
        "layout(std430, binding=0) buffer B { uint v[]; };\n"
        "void main(){ uint i = gl_GlobalInvocationID.x; v[i] = v[i]*2u + 1u; }\n";
    GLuint sh = glCreateShader(GL_COMPUTE_SHADER);
    glShaderSource(sh, 1, &cs, NULL); glCompileShader(sh);
    GLint ok = 0; glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) { char log[2048]; GLsizei l; glGetShaderInfoLog(sh, sizeof log, &l, log);
        printf("compute 着色器编译失败:\n%s\nRESULT compute: 不可用\n", log); return; }
    GLuint p = pCreateProgram(); pAttachShader(p, sh); pLinkProgram(p);
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) { char log[2048]; GLsizei l; glGetProgramInfoLog(p, sizeof log, &l, log);
        printf("链接失败:\n%s\nRESULT compute: 不可用\n", log); return; }
    enum { N = 64 };
    GLuint in[N]; for (int i = 0; i < N; i++) in[i] = (GLuint)i;
    GLuint buf = 0; glGenBuffers(1, &buf);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, buf);
    glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof in, in, GL_DYNAMIC_COPY);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, buf);
    pUseProgram(p);
    pDispatchCompute(1, 1, 1);
    pMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
    glFinish();
    GLuint out[N] = {0};
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof out, out);
    GLenum e = glGetError();
    int bad = 0;
    for (int i = 0; i < N; i++) if (out[i] != (GLuint)(2*i+1)) bad++;
    printf("  compute 读回: v[0]=%u(期望1) v[1]=%u(期望3) v[63]=%u(期望127) 错的=%d glErr=0x%x\n",
           out[0], out[1], out[63], bad, e);
    printf("RESULT compute: %s\n", (e == 0 && bad == 0) ? "可用（GLSL 310 es 路径）" : "不可用/结果错误");
    glDeleteBuffers(1, &buf); glDeleteProgram(p); glDeleteShader(sh);
    while (glGetError()) {}
}

/* ---------------- dual source blend ---------------- */
static const char *VS_Q =
    "#version 330 core\n"
    "layout(location=0) in vec2 pos;\n"
    "void main(){ gl_Position = vec4(pos,0.0,1.0); }\n";

static void do_dualsrc(void)
{
    GLint mds = 0; glGetIntegerv(GL_MAX_DUAL_SOURCE_DRAW_BUFFERS, &mds);
    printf("GL_MAX_DUAL_SOURCE_DRAW_BUFFERS = %d\n", mds);
    if (!pBindFragDataLocationIndexed) { printf("RESULT dualsrc: 无 glBindFragDataLocationIndexed（不支持）\n"); return; }
    const char *fs =
        "#version 330 core\n"
        "out vec4 c0;\n"
        "out vec4 c1;\n"
        "void main(){ c0 = vec4(1.0,0.0,0.0,1.0); c1 = vec4(0.0,1.0,0.0,1.0); }\n";
    GLuint tex = 0, fbo = 0, vao = 0;
    pGenTextures(1, &tex); pBindTexture(GL_TEXTURE_2D, tex);
    pTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 8, 8);
    pGenFramebuffers(1, &fbo); pBindFramebuffer(GL_FRAMEBUFFER, fbo);
    pFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, tex, 0);
    GLenum db[1] = { GL_COLOR_ATTACHMENT0 }; pDrawBuffers(1, db);
    GLuint v = mkshader(GL_VERTEX_SHADER, VS_Q), f = mkshader(GL_FRAGMENT_SHADER, fs);
    GLuint p = pCreateProgram(); pAttachShader(p, v); pAttachShader(p, f);
    pBindFragDataLocationIndexed(p, 0, 0, "c0");
    pBindFragDataLocationIndexed(p, 0, 1, "c1");
    pLinkProgram(p);
    GLint ok = 0; pGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) { char log[2048]; GLsizei l; pGetProgramInfoLog(p, sizeof log, &l, log);
        printf("链接失败(双源输出):\n%s\nRESULT dualsrc: 不支持\n", log); return; }
    pUseProgram(p);
    glViewport(0, 0, 8, 8);
    glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_BLEND);
    /* 取源 1 的颜色：结果应为 src1 = 绿 */
    glBlendFuncSeparate(GL_SRC1_COLOR, GL_ZERO, GL_SRC1_ALPHA, GL_ZERO);
    pGenVertexArrays(1, &vao); pBindVertexArray(vao);
    quad(-1, -1, 1, 1);
    glFinish();
    GLenum e = glGetError();
    unsigned char px[4] = {0};
    glReadPixels(0,0,1,1,GL_RGBA,GL_UNSIGNED_BYTE, px);
    int pass = (e == 0) && px[0] < 8 && px[1] > 247;
    printf("  混合后像素 = (%d,%d,%d,%d) 期望(0,255,0,255)  glErr=0x%x\n", px[0], px[1], px[2], px[3], e);
    /* 第二个判据：SRC1_ALPHA 作因子 */
    glClear(GL_COLOR_BUFFER_BIT);
    glBlendFuncSeparate(GL_ONE, GL_ZERO, GL_SRC1_ALPHA, GL_ZERO);
    quad(-1, -1, 1, 1); glFinish();
    unsigned char px2[4] = {0};
    glReadPixels(0,0,1,1,GL_RGBA,GL_UNSIGNED_BYTE, px2);
    printf("  第二判据像素 = (%d,%d,%d,%d) 期望(255,0,0,255)\n", px2[0], px2[1], px2[2], px2[3]);
    printf("RESULT dualsrc: %s\n", pass ? "硬件支持（SRC1 因子生效）" : "不支持或行为不符");
    glDisable(GL_BLEND);
    while (glGetError()) {}
}

/* ---------------- MRT ---------------- */
static void do_mrt(int want)
{
    GLint mdb = 0; glGetIntegerv(GL_MAX_DRAW_BUFFERS, &mdb);
    printf("GL_MAX_DRAW_BUFFERS = %d  请求 %d\n", mdb, want);
    if (want > mdb) { printf("RESULT mrt: 驱动上限 %d，无法测 %d（需抬 PIPE_CAP_MAX_RENDER_TARGETS）\n", mdb, want); return; }
    GLuint tex[8] = {0}, fbo = 0, vao = 0;
    pGenTextures(want, tex);
    for (int i = 0; i < want; i++) {
        pBindTexture(GL_TEXTURE_2D, tex[i]);
        pTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 8, 8);
    }
    pGenFramebuffers(1, &fbo); pBindFramebuffer(GL_FRAMEBUFFER, fbo);
    GLenum db[8];
    for (int i = 0; i < want; i++) {
        pFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + i, tex[i], 0);
        db[i] = GL_COLOR_ATTACHMENT0 + i;
    }
    pDrawBuffers(want, db);
    GLenum st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    if (st != GL_FRAMEBUFFER_COMPLETE) { printf("  FBO 不完整 status=0x%x\nRESULT mrt: FAIL\n", st); return; }
    char fs[4096]; int off = 0;
    off += sprintf(fs+off, "#version 330 core\n");
    for (int i = 0; i < want; i++) off += sprintf(fs+off, "layout(location=%d) out vec4 o%d;\n", i, i);
    off += sprintf(fs+off, "void main(){");
    for (int i = 0; i < want; i++)
        off += sprintf(fs+off, " o%d = vec4(%d.0/255.0, (255-%d)/255.0, 0.5, 1.0);", i, 10+i*30, 10+i*30);
    off += sprintf(fs+off, " }\n");
    GLuint v = mkshader(GL_VERTEX_SHADER, VS_Q), f = mkshader(GL_FRAGMENT_SHADER, fs);
    if (!f) { printf("RESULT mrt: 片段着色器 %d 路输出编译失败\n", want); return; }
    GLuint p = pCreateProgram(); pAttachShader(p, v); pAttachShader(p, f); pLinkProgram(p);
    GLint ok = 0; pGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) { char log[2048]; GLsizei l; pGetProgramInfoLog(p, sizeof log, &l, log);
        printf("链接失败:\n%s\nRESULT mrt: FAIL\n", log); return; }
    pUseProgram(p);
    glViewport(0, 0, 8, 8); glClearColor(0,0,0,1);
    int blend = getenv("MWV207_MRT_BLEND") != NULL;
    if (blend) { glEnable(GL_BLEND);
        glBlendColor(0,0,0,0.5f);
        glBlendFunc(GL_CONSTANT_ALPHA, GL_ONE_MINUS_CONSTANT_ALPHA); }
    for (int i = 0; i < want; i++) glClear(GL_COLOR_BUFFER_BIT);
    pGenVertexArrays(1, &vao); pBindVertexArray(vao);
    quad(-1, -1, 1, 1); glFinish();
    GLenum e = glGetError();
    int bad = 0;
    for (int i = 0; i < want; i++) {
        pBindTexture(GL_TEXTURE_2D, tex[i]);
        unsigned char px[4] = {0};
        glReadBuffer(GL_COLOR_ATTACHMENT0 + i);
        glReadPixels(0,0,1,1,GL_RGBA,GL_UNSIGNED_BYTE, px);
        int er = 10 + i * 30, eg = 255 - er;
        if (blend) { er = er / 2; eg = eg / 2; }
        int good = (abs(px[0]-er) <= 3) && (abs(px[1]-eg) <= 3);
        printf("  RT%-2d 得到(%3d,%3d,%3d) 期望(%3d,%3d,128) %s\n", i, px[0],px[1],px[2], er, eg, good?"OK":"错");
        if (!good) bad++;
    }
    printf("RESULT mrt: %d 路 %s (glErr=0x%x)\n", want, bad ? "有错误" : "全部正确", e);
    while (glGetError()) {}
}

/* ---------------- texture size ---------------- */
static void do_texsize(int want)
{
    GLint mx = 0; glGetIntegerv(GL_MAX_TEXTURE_SIZE, &mx);
    printf("GL_MAX_TEXTURE_SIZE = %d  请求 %d\n", mx, want);
    GLuint tex = 0; pGenTextures(1, &tex); pBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    pTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, want, want);
    GLenum e1 = glGetError();
    /* 渲染进它，再读回角落，验证真能承载 */
    GLuint fbo = 0; pGenFramebuffers(1, &fbo); pBindFramebuffer(GL_FRAMEBUFFER, fbo);
    pFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, tex, 0);
    GLenum st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    glViewport(0, 0, want, want); glClearColor(0.25f, 0.5f, 0.75f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT); glFinish();
    GLenum e2 = glGetError();
    unsigned char px[4] = {0};
    glReadPixels(0,0,1,1,GL_RGBA,GL_UNSIGNED_BYTE, px);
    int good = (st == GL_FRAMEBUFFER_COMPLETE) && abs(px[0]-64) <= 2 && abs(px[1]-128) <= 2 && abs(px[2]-191) <= 2;
    printf("  glTexStorage2D err=0x%x  FBO status=0x%x  读回(%d,%d,%d) 期望(64,128,191)\n",
           e1, st, px[0], px[1], px[2]);
    printf("RESULT texsize: %d %s\n", want, good ? "可用" : "不可用");
    glDeleteTextures(1, &tex); glDeleteFramebuffers(1, &fbo);
    while (glGetError()) {}
}

/* ---------------- MSAA ---------------- */
static void do_msaa(int want)
{
    GLint mxs = 0; glGetIntegerv(GL_MAX_SAMPLES, &mxs);
    printf("GL_MAX_SAMPLES = %d  请求 %d\n", mxs, want);
    GLuint rb = 0; glGenRenderbuffers(1, &rb); glBindRenderbuffer(GL_RENDERBUFFER, rb);
    glRenderbufferStorageMultisample(GL_RENDERBUFFER, want, GL_RGBA8, 64, 64);
    GLenum e1 = glGetError();
    GLuint fbo = 0; pGenFramebuffers(1, &fbo); pBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb);
    GLenum st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    GLint got = 0; glBindRenderbuffer(GL_RENDERBUFFER, rb);
    glGetRenderbufferParameteriv(GL_RENDERBUFFER, GL_RENDERBUFFER_SAMPLES, &got);
    printf("  分配 err=0x%x  FBO status=0x%x  实际采样数=%d\n", e1, st, got);
    glViewport(0,0,64,64); glClearColor(0.5f,0.25f,0.125f,1.0f); glClear(GL_COLOR_BUFFER_BIT); glFinish();
    GLenum e2 = glGetError();
    printf("RESULT msaa: %d %s (clear err=0x%x)\n", want,
           (st == GL_FRAMEBUFFER_COMPLETE && got == want && e2 == 0) ? "可用" : "不可用", e2);
    glDeleteRenderbuffers(1, &rb); glDeleteFramebuffers(1, &fbo);
    while (glGetError()) {}
}

/* ---------------- SSBO / 64-bit atomic ---------------- */
static void do_ssbo(void)
{
    GLint64 sz = 0; glGetInteger64v(GL_MAX_SHADER_STORAGE_BLOCK_SIZE, &sz);
    GLint binds = 0; glGetIntegerv(GL_MAX_SHADER_STORAGE_BUFFER_BINDINGS, &binds);
    printf("MAX_SSBO_SIZE = %lld  MAX_SSBO_BINDINGS = %d\n", (long long)sz, binds);
    /* 64 位原子：写 uint64 数组，atomicAdd 后回读 */
    const char *cs =
        "#version 430 core\n"
        "layout(local_size_x=1) in;\n"
        "layout(std430, binding=0) buffer B { uint64_t v; } b;\n"
        "void main(){ atomicAdd(b.v, uint64_t(7)); }\n";
    GLuint s = mkshader(GL_COMPUTE_SHADER, cs);
    if (!s) { printf("RESULT ssbo: 64 位 atomicAdd 着色器编译失败\n"); return; }
    GLuint p = pCreateProgram(); pAttachShader(p, s); pLinkProgram(p);
    GLint ok = 0; pGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) { char log[2048]; GLsizei l; pGetProgramInfoLog(p, sizeof log, &l, log);
        printf("链接失败:\n%s\nRESULT ssbo: 64 位原子不支持\n", log); return; }
    GLuint bo = 0; glGenBuffers(1, &bo);
    unsigned long long init = 5, out = 0;
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, bo);
    glBufferData(GL_SHADER_STORAGE_BUFFER, 16, &init, GL_DYNAMIC_COPY);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, bo);
    pUseProgram(p);
    glDispatchCompute(4, 1, 1);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
    glFinish();
    GLenum e = glGetError();
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, bo);
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, 8, &out);
    printf("  64 位 atomicAdd: 5 + 4*7 = 33, 得到 %llu  glErr=0x%x\n", out, e);
    printf("RESULT ssbo64: %s\n", (out == 33) ? "可用" : "不可用");
    while (glGetError()) {}
}

/* ---------------- tessellation ---------------- */
static void do_tess(void)
{
    GLint mpv = 0, mtl = 0;
    glGetIntegerv(GL_MAX_PATCH_VERTICES, &mpv);
    glGetIntegerv(GL_MAX_TESS_GEN_LEVEL, &mtl);
    printf("MAX_PATCH_VERTICES = %d  MAX_TESS_GEN_LEVEL = %d\n", mpv, mtl);
    const char *vs = "#version 400 core\nlayout(location=0) in vec2 p;\nvoid main(){gl_Position=vec4(p,0,1);}\n";
    const char *tcs =
        "#version 400 core\n"
        "layout(vertices=3) out;\n"
        "void main(){ if(gl_InvocationID==0){ gl_TessLevelOuter[0]=4.0; gl_TessLevelOuter[1]=4.0; gl_TessLevelOuter[2]=4.0; gl_TessLevelInner[0]=4.0; } gl_out[gl_InvocationID].gl_Position=gl_in[gl_InvocationID].gl_Position; }\n";
    const char *tes =
        "#version 400 core\n"
        "layout(triangles, ccw) in;\n"
        "void main(){ gl_Position = gl_in[0].gl_Position * gl_TessCoord.x + gl_in[1].gl_Position * gl_TessCoord.y + gl_in[2].gl_Position * gl_TessCoord.z; gl_Position.w = 1.0; }\n";
    const char *fs = "#version 400 core\nout vec4 c;\nvoid main(){ c=vec4(0,1,0,1); }\n";
    GLuint v = mkshader(GL_VERTEX_SHADER, vs), tc = mkshader(GL_TESS_CONTROL_SHADER, tcs),
           te = mkshader(GL_TESS_EVALUATION_SHADER, tes), f = mkshader(GL_FRAGMENT_SHADER, fs);
    if (!v || !tc || !te || !f) { printf("RESULT tess: 着色器失败\n"); return; }
    GLuint p = pCreateProgram(); pAttachShader(p,v); pAttachShader(p,tc); pAttachShader(p,te); pAttachShader(p,f);
    pLinkProgram(p);
    GLint ok = 0; pGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) { char log[2048]; GLsizei l; pGetProgramInfoLog(p, sizeof log, &l, log);
        printf("链接失败:\n%s\nRESULT tess: 失败\n", log); return; }
    GLuint tex = 0, fbo = 0, vao = 0;
    pGenTextures(1, &tex); pBindTexture(GL_TEXTURE_2D, tex);
    pTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 64, 64);
    pGenFramebuffers(1, &fbo); pBindFramebuffer(GL_FRAMEBUFFER, fbo);
    pFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, tex, 0);
    GLenum db[1] = { GL_COLOR_ATTACHMENT0 }; pDrawBuffers(1, db);
    glViewport(0,0,64,64); glClearColor(0,0,0,1); glClear(GL_COLOR_BUFFER_BIT);
    pUseProgram(p); glPatchParameteri(GL_PATCH_VERTICES, 3);
    pGenVertexArrays(1, &vao); pBindVertexArray(vao);
    GLfloat vv[] = { -0.9f,-0.9f, 0.9f,-0.9f, 0.0f,0.9f };
    bind_attrs(vv, sizeof vv, 2);
    glDrawArrays(GL_PATCHES, 0, 3);
    glFinish();
    GLenum e = glGetError();
    unsigned char px[4] = {0};
    glReadPixels(32,32,1,1,GL_RGBA,GL_UNSIGNED_BYTE, px);
    printf("  细分三角内像素 = (%d,%d,%d)  glErr=0x%x\n", px[0], px[1], px[2], e);
    printf("RESULT tess: %s\n", (px[1] > 200 && e == 0) ? "可用" : "失败");
    while (glGetError()) {}
}

int main(int argc, char **argv)
{
    if (argc < 2) { fprintf(stderr, "用法: %s limits|layers|dualsrc|mrt N|texsize N|msaa N|ssbo|tess\n", argv[0]); return 1; }
    int rc = init(); if (rc) return rc;
    const char *w = argv[1];
    if (!strcmp(w, "limits")) do_limits();
    else if (!strcmp(w, "layers")) do_layers();
    else if (!strcmp(w, "layersN")) { int n = argc>2?atoi(argv[2]):2; printf("N=%d -> %s\n", n, try_layers(n,1)?"PASS":"FAIL"); }
    else if (!strcmp(w, "layers_draw")) do_layers_draw(argc > 2 ? atoi(argv[2]) : 4);
    else if (!strcmp(w, "compute")) do_compute();
    else if (!strcmp(w, "dualsrc")) do_dualsrc();
    else if (!strcmp(w, "mrt")) do_mrt(argc > 2 ? atoi(argv[2]) : 4);
    else if (!strcmp(w, "texsize")) do_texsize(argc > 2 ? atoi(argv[2]) : 16384);
    else if (!strcmp(w, "msaa")) do_msaa(argc > 2 ? atoi(argv[2]) : 8);
    else if (!strcmp(w, "ssbo")) do_ssbo();
    else if (!strcmp(w, "tess")) do_tess();
    else { fprintf(stderr, "未知子测试 %s\n", w); return 1; }
    glXMakeCurrent(dpy, None, NULL);
    glXDestroyContext(dpy, ctx);
    XCloseDisplay(dpy);
    return 0;
}
