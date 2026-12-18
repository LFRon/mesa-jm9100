/* 显存泄漏探针: 在单个进程内反复分配/释放, 每轮读 KMD 记账的 VRAM/GTT 用量。
 * mode 0: 纹理 + FBO 附着 churn
 * mode 1: EGL ctx 反复创建/销毁
 * mode 2: shader/program churn
 * mode 3: VBO(缓冲区) churn
 * mode 4: glReadPixels(回读暂存) churn
 */
#include <EGL/egl.h>
#include <gbm.h>
#include <GLES2/gl2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>

static unsigned long long rd(const char *n){
  char p[256]; FILE *f; unsigned long long v=0;
  snprintf(p,sizeof p,"/sys/class/drm/card0/device/%s",n);
  f=fopen(p,"r"); if(!f) return 0; if(fscanf(f,"%llu",&v)!=1) v=0; fclose(f); return v;
}
static unsigned long rss(void){
  FILE *f=fopen("/proc/self/status","r"); char l[256]; unsigned long v=0;
  if(!f) return 0;
  while(fgets(l,sizeof l,f)) if(!strncmp(l,"VmRSS:",6)){ sscanf(l+6,"%lu",&v); break; }
  fclose(f); return v;
}
static void snap(const char *tag,int round){
  printf("%-10s r%-3d vram_used=%llu gtt_used=%llu rss_kb=%lu\n",
         tag, round, rd("mem_info_vram_used"), rd("mem_info_gtt_used"), rss());
  fflush(stdout);
}

static const char *VS="attribute vec2 p;void main(){gl_Position=vec4(p,0.,1.);}";
static const char *FS="precision mediump float;void main(){gl_FragColor=vec4(1.);}";

int main(int argc,char**argv){
  int mode=argc>1?atoi(argv[1]):0;
  int rounds=argc>2?atoi(argv[2]):20;
  int per=argc>3?atoi(argv[3]):8;
  int SZ=argc>4?atoi(argv[4]):1024;
  int fd=open("/dev/dri/renderD128",O_RDWR);
  if(fd<0){perror("open renderD128");return 1;}
  struct gbm_device*gbm=gbm_create_device(fd);
  if(!gbm){printf("gbm fail\n");return 1;}
  EGLDisplay d=eglGetPlatformDisplay(0x31D7,(void*)gbm,NULL);
  eglInitialize(d,NULL,NULL);
  eglBindAPI(EGL_OPENGL_ES_API);
  EGLConfig c;EGLint n;EGLint attr[]={EGL_SURFACE_TYPE,EGL_WINDOW_BIT,EGL_RENDERABLE_TYPE,EGL_OPENGL_ES2_BIT,EGL_RED_SIZE,8,EGL_GREEN_SIZE,8,EGL_BLUE_SIZE,8,EGL_ALPHA_SIZE,8,EGL_NONE};
  eglChooseConfig(d,attr,&c,1,&n);
  struct gbm_surface*gs=gbm_surface_create(gbm,64,64,GBM_FORMAT_ARGB8888,GBM_BO_USE_RENDERING);
  EGLSurface s=eglCreateWindowSurface(d,c,(EGLNativeWindowType)gs,NULL);
  EGLint ctxattr[]={EGL_CONTEXT_CLIENT_VERSION,2,EGL_NONE};
  EGLContext ctx=eglCreateContext(d,c,EGL_NO_CONTEXT,ctxattr);
  eglMakeCurrent(d,s,s,ctx);
  printf("mode=%d rounds=%d per=%d size=%d | GL %s | %s\n",mode,rounds,per,SZ,
         glGetString(GL_VERSION),glGetString(GL_RENDERER));
  snap("cold",0);
  for(int r=1;r<=rounds;r++){
    if(mode==0){
      GLuint tex[64],fbo; if(per>64)per=64;
      glGenFramebuffers(1,&fbo); glBindFramebuffer(GL_FRAMEBUFFER,fbo);
      glGenTextures(per,tex);
      for(int i=0;i<per;i++){
        glBindTexture(GL_TEXTURE_2D,tex[i]);
        glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,SZ,SZ,0,GL_RGBA,GL_UNSIGNED_BYTE,NULL);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
        glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,tex[i],0);
        glClearColor(0.2f,0.3f,0.4f,1.f); glClear(GL_COLOR_BUFFER_BIT);
      }
      glFinish();
      glBindFramebuffer(GL_FRAMEBUFFER,0);
      glDeleteTextures(per,tex); glDeleteFramebuffers(1,&fbo); glFinish();
    } else if(mode==1){
      for(int i=0;i<per;i++){
        EGLContext c2=eglCreateContext(d,c,EGL_NO_CONTEXT,ctxattr);
        eglMakeCurrent(d,s,s,c2);
        GLuint t; glGenTextures(1,&t); glBindTexture(GL_TEXTURE_2D,t);
        glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,1920,1080,0,GL_RGBA,GL_UNSIGNED_BYTE,NULL);
        glFinish(); glDeleteTextures(1,&t);
        eglMakeCurrent(d,EGL_NO_SURFACE,EGL_NO_SURFACE,EGL_NO_CONTEXT);
        eglDestroyContext(d,c2);
      }
      eglMakeCurrent(d,s,s,ctx);
    } else if(mode==2){
      for(int i=0;i<per;i++){
        GLuint v=glCreateShader(GL_VERTEX_SHADER);glShaderSource(v,1,&VS,NULL);glCompileShader(v);
        GLuint f=glCreateShader(GL_FRAGMENT_SHADER);glShaderSource(f,1,&FS,NULL);glCompileShader(f);
        GLuint p=glCreateProgram();glAttachShader(p,v);glAttachShader(p,f);glLinkProgram(p);
        glDeleteShader(v);glDeleteShader(f);glDeleteProgram(p);
      }
    } else if(mode==3){
      GLuint b[64]; if(per>64)per=64;
      glGenBuffers(per,b);
      for(int i=0;i<per;i++){
        glBindBuffer(GL_ARRAY_BUFFER,b[i]);
        glBufferData(GL_ARRAY_BUFFER,(GLsizeiptr)SZ*SZ*4,NULL,GL_DYNAMIC_DRAW);
      }
      glFinish(); glDeleteBuffers(per,b); glFinish();
    } else if(mode==4){
      glClearColor(0.1f,0.2f,0.3f,1.f); glClear(GL_COLOR_BUFFER_BIT); glFinish();
      static unsigned char *buf;
      if(!buf) buf=malloc((size_t)SZ*SZ*4);
      for(int i=0;i<per;i++) glReadPixels(0,0,SZ,SZ,GL_RGBA,GL_UNSIGNED_BYTE,buf);
      glFinish();
    }
    snap("round",r);
  }
  glFinish();
  snap("final",rounds);
  return 0;
}
