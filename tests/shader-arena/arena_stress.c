/* arena_stress — 复现 mwv207 "着色器二进制 arena 溢出 -> SIGBUS"
 * 同一个 program，反复改变 blend / blend color / 采样器状态，
 * 每个不同组合都会让驱动烘焙出一个新的着色器变体，往该 shader_state
 * 的 arena BO 里追加代码。旧驱动(写前不检查越界)在变体撑满后 memcpy
 * 越界 -> SIGBUS；新驱动(扩容)应正常跑完。
 *
 * 用法: arena_stress [迭代次数]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <GL/glx.h>
#include <GL/gl.h>

#ifndef GL_COMPARE_REF_TO_TEXTURE
#define GL_COMPARE_REF_TO_TEXTURE 0x884E
#endif
#ifndef GL_TEXTURE_COMPARE_MODE
#define GL_TEXTURE_COMPARE_MODE 0x884C
#endif
#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE 0x812F
#endif
#ifndef GL_CONSTANT_ALPHA
#define GL_CONSTANT_ALPHA 0x8003
#endif
#ifndef GL_SRC_ALPHA_SATURATE
#define GL_SRC_ALPHA_SATURATE 0x0308
#endif

typedef GLuint (*PFNCREATESHADER)(GLenum);
typedef void   (*PFNSHADERSOURCE)(GLuint, GLsizei, const char**, const GLint*);
typedef void   (*PFNCOMPILESHADER)(GLuint);
typedef void   (*PFNGETSHADERIV)(GLuint, GLenum, GLint*);
typedef void   (*PFNGETSHADERINFOLOG)(GLuint, GLsizei, GLsizei*, char*);
typedef GLuint (*PFNCREATEPROGRAM)(void);
typedef void   (*PFNATTACHSHADER)(GLuint, GLuint);
typedef void   (*PFNLINKPROGRAM)(GLuint);
typedef void   (*PFNGETPROGRAMIV)(GLuint, GLenum, GLint*);
typedef void   (*PFNGETPROGRAMINFOLOG)(GLuint, GLsizei, GLsizei*, char*);
typedef void   (*PFNUSEPROGRAM)(GLuint);
typedef GLint  (*PFNGETUNIFORMLOCATION)(GLuint, const char*);
typedef void   (*PFNUNIFORM1F)(GLint, GLfloat);
typedef void   (*PFNGENBUFFERS)(GLsizei, GLuint*);
typedef void   (*PFNBUFFERDATA)(GLenum, GLsizeiptr, const void*, GLenum);
typedef void   (*PFNBINDBUFFER)(GLenum, GLuint);
typedef void   (*PFNVERTEXATTRIBPOINTER)(GLuint, GLint, GLenum, GLboolean, GLsizei, const void*);
typedef void   (*PFNENABLEVERTEXATTRIBARRAY)(GLuint);

static PFNCREATESHADER pCreateShader;
static PFNSHADERSOURCE pShaderSource;
static PFNCOMPILESHADER pCompileShader;
static PFNGETSHADERIV pGetShaderiv;
static PFNGETSHADERINFOLOG pGetShaderInfoLog;
static PFNCREATEPROGRAM pCreateProgram;
static PFNATTACHSHADER pAttachShader;
static PFNLINKPROGRAM pLinkProgram;
static PFNGETPROGRAMIV pGetProgramiv;
static PFNGETPROGRAMINFOLOG pGetProgramInfoLog;
static PFNUSEPROGRAM pUseProgram;
static PFNGETUNIFORMLOCATION pGetUniformLocation;
static PFNUNIFORM1F pUniform1f;
static PFNGENBUFFERS pGenBuffers;
static PFNBUFFERDATA pBufferData;
static PFNBINDBUFFER pBindBuffer;
static PFNVERTEXATTRIBPOINTER pVertexAttribPointer;
static PFNENABLEVERTEXATTRIBARRAY pEnableVertexAttribArray;

#define LOAD(n, g) do { *(void**)&n = (void*)glXGetProcAddressARB((const GLubyte*)(g)); \
   if (!n) { fprintf(stderr, "缺函数 %s\n", (g)); return 3; } } while (0)

static GLuint mk(GLenum t, const char *src)
{
   GLuint s = pCreateShader(t);
   GLint ok = 0;
   char log[4096];
   pShaderSource(s, 1, &src, NULL);
   pCompileShader(s);
   pGetShaderiv(s, GL_COMPILE_STATUS, &ok);
   if (!ok) {
      pGetShaderInfoLog(s, sizeof log, NULL, log);
      fprintf(stderr, "shader 编译失败: %s\n", log);
      exit(4);
   }
   return s;
}

int main(int argc, char **argv)
{
   int N = argc > 1 ? atoi(argv[1]) : 30000;
   Display *dpy = XOpenDisplay(NULL);
   if (!dpy) { fprintf(stderr, "打不开 DISPLAY\n"); return 2; }

   int n = 0, best = -1, bestdb = -1;
   GLXFBConfig *cfgs = glXGetFBConfigs(dpy, DefaultScreen(dpy), &n);
   for (int i = 0; i < n; i++) {
      int r = 0, g = 0, b = 0, a = 0, db = 0;
      glXGetFBConfigAttrib(dpy, cfgs[i], GLX_RED_SIZE, &r);
      glXGetFBConfigAttrib(dpy, cfgs[i], GLX_GREEN_SIZE, &g);
      glXGetFBConfigAttrib(dpy, cfgs[i], GLX_BLUE_SIZE, &b);
      glXGetFBConfigAttrib(dpy, cfgs[i], GLX_ALPHA_SIZE, &a);
      glXGetFBConfigAttrib(dpy, cfgs[i], GLX_DOUBLEBUFFER, &db);
      if (r >= 8 && g >= 8 && b >= 8 && a >= 8 && db) { best = i; bestdb = 1; break; }
      if (r >= 8 && g >= 8 && b >= 8 && db && best < 0) best = i;
   }
   if (best < 0) { fprintf(stderr, "没有合适的 FBConfig\n"); return 2; }

   XVisualInfo *vi = glXGetVisualFromFBConfig(dpy, cfgs[best]);
   Window root = RootWindow(dpy, vi->screen);
   XSetWindowAttributes swa = { .colormap = XCreateColormap(dpy, root, vi->visual, AllocNone),
                                .event_mask = 0 };
   Window win = XCreateWindow(dpy, root, 0, 0, 64, 64, 0, vi->depth, InputOutput,
                              vi->visual, CWColormap | CWEventMask, &swa);
   GLXContext ctx = glXCreateNewContext(dpy, cfgs[best], GLX_RGBA_TYPE, NULL, True);
   if (!ctx || !glXMakeCurrent(dpy, win, ctx)) { fprintf(stderr, "建 context 失败\n"); return 2; }

   printf("GL: %s | %s\n", glGetString(GL_RENDERER), glGetString(GL_VERSION));

   LOAD(pCreateShader, "glCreateShader"); LOAD(pShaderSource, "glShaderSource"); LOAD(pCompileShader, "glCompileShader"); LOAD(pGetShaderiv, "glGetShaderiv");
   LOAD(pGetShaderInfoLog, "glGetShaderInfoLog"); LOAD(pCreateProgram, "glCreateProgram"); LOAD(pAttachShader, "glAttachShader"); LOAD(pLinkProgram, "glLinkProgram");
   LOAD(pGetProgramiv, "glGetProgramiv"); LOAD(pGetProgramInfoLog, "glGetProgramInfoLog"); LOAD(pUseProgram, "glUseProgram"); LOAD(pGetUniformLocation, "glGetUniformLocation");
   LOAD(pUniform1f, "glUniform1f"); LOAD(pGenBuffers, "glGenBuffers"); LOAD(pBufferData, "glBufferData"); LOAD(pBindBuffer, "glBindBuffer");
   LOAD(pVertexAttribPointer, "glVertexAttribPointer"); LOAD(pEnableVertexAttribArray, "glEnableVertexAttribArray");

   const char *vs_src =
      "#version 130\n"
      "in vec2 pos;\n"
      "void main() { gl_Position = vec4(pos, 0.0, 1.0); }\n";
   const char *fs_src =
      "#version 130\n"
      "uniform float u_tint;\n"
      "out vec4 o_color;\n"
      "void main() { o_color = vec4(u_tint, 0.35, 1.0 - u_tint, 0.75); }\n";

   GLuint vs = mk(GL_VERTEX_SHADER, vs_src);
   GLuint fs = mk(GL_FRAGMENT_SHADER, fs_src);
   GLuint prog = pCreateProgram();
   GLint ok = 0;
   char log[4096];
   pAttachShader(prog, vs);
   pAttachShader(prog, fs);
   glBindAttribLocation(prog, 0, "pos");
   pLinkProgram(prog);
   pGetProgramiv(prog, GL_LINK_STATUS, &ok);
   if (!ok) { pGetProgramInfoLog(prog, sizeof log, NULL, log); fprintf(stderr, "link 失败: %s\n", log); return 4; }
   pUseProgram(prog);

   GLint u_tint = pGetUniformLocation(prog, "u_tint");

   float verts[6] = { -1.f, -1.f, 3.f, -1.f, -1.f, 3.f };
   GLuint vbo = 0;
   pGenBuffers(1, &vbo);
   pBindBuffer(GL_ARRAY_BUFFER, vbo);
   pBufferData(GL_ARRAY_BUFFER, sizeof verts, verts, GL_STATIC_DRAW);
   GLint loc_pos = 0;
   pEnableVertexAttribArray((GLuint)loc_pos);
   pVertexAttribPointer((GLuint)loc_pos, 2, GL_FLOAT, GL_FALSE, 8, (const void *)0);

   /* 32 张纹理，filter/wrap 组合各不相同 -> 采样器视图变化 */
   GLuint tex[32];
   glGenTextures(32, tex);
   for (int i = 0; i < 32; i++) {
      unsigned int px[16];
      for (int j = 0; j < 16; j++) px[j] = 0x7f3f9fbfu ^ (unsigned)(i * 0x01010101u + j);
      glBindTexture(GL_TEXTURE_2D, tex[i]);
      glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                      (i & 1) ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, (i & 2) ? GL_NEAREST : GL_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, (i & 4) ? GL_CLAMP_TO_EDGE : GL_REPEAT);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, (i & 8) ? GL_CLAMP_TO_EDGE : GL_REPEAT);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, (i & 16) ? GL_COMPARE_REF_TO_TEXTURE : GL_NONE);
   }

   static const GLenum sf[8] = { GL_ZERO, GL_ONE, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA,
                                  GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA, GL_SRC_COLOR, GL_ONE_MINUS_SRC_COLOR };
   static const GLenum df[8] = { GL_ZERO, GL_ONE, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA,
                                  GL_DST_COLOR, GL_ONE_MINUS_DST_COLOR, GL_SRC_ALPHA_SATURATE, GL_CONSTANT_ALPHA };

   glViewport(0, 0, 64, 64);
   glEnable(GL_BLEND);
   glClearColor(0.f, 0.f, 0.f, 1.f);

   for (int i = 0; i < N; i++) {
      glBindTexture(GL_TEXTURE_2D, tex[i & 31]);
      glBlendFuncSeparate(sf[(i >> 0) & 7], df[(i >> 3) & 7], sf[(i >> 6) & 7], df[(i >> 9) & 7]);
      glBlendColor((float)((i >> 12) & 7) / 8.f, (float)((i >> 15) & 7) / 8.f,
                   (float)((i >> 18) & 7) / 8.f, (float)((i >> 21) & 7) / 8.f);
      pUniform1f(u_tint, (float)(i & 255) / 255.f);
      glDrawArrays(GL_TRIANGLES, 0, 3);
      if ((i & 255) == 255) {
         glFinish();
         printf("\r%d", i + 1);
         fflush(stdout);
      }
   }
   glFinish();
   printf("\nDONE %d 次绘制未崩溃\n", N);
   return 0;
}
