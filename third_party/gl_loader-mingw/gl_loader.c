#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <string.h>

// Need to include GL for type constants
#include <GL/gl.h>

#include "gl_loader.h"

// Helper: load a function pointer from opengl32.dll or wglGetProcAddress
static void* load_gl_func(const char* name) {
    // Try wglGetProcAddress first (handles GL 1.1+ extensions)
    HMODULE hmod = GetModuleHandleA("opengl32.dll");
    if (!hmod) return NULL;

    // Use wglGetProcAddress via GetProcAddress
    typedef PROC (WINAPI *WGL_GETPROCADDRESSPROC)(LPCSTR);
    WGL_GETPROCADDRESSPROC wglGetProcAddr = (WGL_GETPROCADDRESSPROC)
        GetProcAddress(hmod, "wglGetProcAddress");
    if (wglGetProcAddr) {
        PROC addr = wglGetProcAddr(name);
        if (addr) return (void*)addr;
    }

    // Fallback to opengl32.dll exports
    return (void*)GetProcAddress(hmod, name);
}

// Macro to load one function
#define LOAD_FUNC(ptr, name) \
    do { \
        *(void**)(&ptr) = load_gl_func(name); \
        if (!ptr) return -1; \
    } while(0)

int gl_loader_init(void) {
    LOAD_FUNC(gl_GenBuffers,             "glGenBuffers");
    LOAD_FUNC(gl_DeleteBuffers,          "glDeleteBuffers");
    LOAD_FUNC(gl_BindBuffer,             "glBindBuffer");
    LOAD_FUNC(gl_BufferData,             "glBufferData");
    LOAD_FUNC(gl_BufferSubData,          "glBufferSubData");
    LOAD_FUNC(gl_CreateShader,           "glCreateShader");
    LOAD_FUNC(gl_ShaderSource,           "glShaderSource");
    LOAD_FUNC(gl_CompileShader,          "glCompileShader");
    LOAD_FUNC(gl_GetShaderiv,            "glGetShaderiv");
    LOAD_FUNC(gl_GetShaderInfoLog,       "glGetShaderInfoLog");
    LOAD_FUNC(gl_CreateProgram,          "glCreateProgram");
    LOAD_FUNC(gl_AttachShader,           "glAttachShader");
    LOAD_FUNC(gl_LinkProgram,            "glLinkProgram");
    LOAD_FUNC(gl_GetProgramiv,           "glGetProgramiv");
    LOAD_FUNC(gl_GetProgramInfoLog,      "glGetProgramInfoLog");
    LOAD_FUNC(gl_DeleteShader,           "glDeleteShader");
    LOAD_FUNC(gl_DeleteProgram,          "glDeleteProgram");
    LOAD_FUNC(gl_UseProgram,             "glUseProgram");
    LOAD_FUNC(gl_GetUniformLocation,     "glGetUniformLocation");
    LOAD_FUNC(gl_Uniform2f,              "glUniform2f");
    LOAD_FUNC(gl_Uniform2i,              "glUniform2i");
    LOAD_FUNC(gl_Uniform1iv,             "glUniform1iv");
    LOAD_FUNC(gl_Uniform2iv,             "glUniform2iv");
    LOAD_FUNC(gl_Uniform1f,              "glUniform1f");
    LOAD_FUNC(gl_Uniform1fv,             "glUniform1fv");
    LOAD_FUNC(gl_Uniform3f,              "glUniform3f");
    LOAD_FUNC(gl_Uniform4f,              "glUniform4f");
    LOAD_FUNC(gl_UniformMatrix3fv,       "glUniformMatrix3fv");
    LOAD_FUNC(gl_UniformMatrix4fv,       "glUniformMatrix4fv");
    LOAD_FUNC(gl_GenFramebuffers,        "glGenFramebuffers");
    LOAD_FUNC(gl_DeleteFramebuffers,     "glDeleteFramebuffers");
    LOAD_FUNC(gl_BindFramebuffer,        "glBindFramebuffer");
    LOAD_FUNC(gl_FramebufferTexture2D,   "glFramebufferTexture2D");
    LOAD_FUNC(gl_FramebufferTexture3D,   "glFramebufferTexture3D");
    LOAD_FUNC(gl_CheckFramebufferStatus, "glCheckFramebufferStatus");
    LOAD_FUNC(gl_GenRenderbuffers,        "glGenRenderbuffers");
    LOAD_FUNC(gl_DeleteRenderbuffers,     "glDeleteRenderbuffers");
    LOAD_FUNC(gl_BindRenderbuffer,        "glBindRenderbuffer");
    LOAD_FUNC(gl_RenderbufferStorage,     "glRenderbufferStorage");
    LOAD_FUNC(gl_FramebufferRenderbuffer, "glFramebufferRenderbuffer");
    LOAD_FUNC(gl_GenTextures,            "glGenTextures");
    LOAD_FUNC(gl_DeleteTextures,         "glDeleteTextures");
    LOAD_FUNC(gl_BindTexture,            "glBindTexture");
    LOAD_FUNC(gl_TexImage2D,             "glTexImage2D");
    LOAD_FUNC(gl_TexImage3D,             "glTexImage3D");
    LOAD_FUNC(gl_TexParameteri,          "glTexParameteri");
    LOAD_FUNC(gl_GenerateMipmap,         "glGenerateMipmap");
    LOAD_FUNC(gl_BlitFramebuffer,        "glBlitFramebuffer");
    LOAD_FUNC(gl_DrawBuffers,            "glDrawBuffers");
    LOAD_FUNC(gl_ClearBufferfv,          "glClearBufferfv");
    LOAD_FUNC(gl_ReadBuffer,             "glReadBuffer");
    LOAD_FUNC(gl_DrawBuffer,             "glDrawBuffer");
    LOAD_FUNC(gl_EnableVertexAttribArray, "glEnableVertexAttribArray");
    LOAD_FUNC(gl_DisableVertexAttribArray, "glDisableVertexAttribArray");
    LOAD_FUNC(gl_VertexAttribPointer,    "glVertexAttribPointer");
    LOAD_FUNC(gl_VertexAttribIPointer,   "glVertexAttribIPointer");
    LOAD_FUNC(gl_Uniform1i,              "glUniform1i");
    // glUniformMatrix4fv：曾经只 DEFINE_PTR 没有 LOAD_FUNC ⇒ 指针恒为 NULL，
    // 真卡上第一次上传矩阵（阴影 pass）就跳地址 0 → 0xC0000005（2026-11-01 实测）。
    // 以后加 GL 入口请同时加 LOAD_FUNC；gl_loader_init 返回非 0 时调用方会 CHECK 崩，
    // 而「漏加 LOAD_FUNC」这种错误不会有任何提示，只能靠这条注释提醒。
    LOAD_FUNC(gl_UniformMatrix4fv,       "glUniformMatrix4fv");
    LOAD_FUNC(gl_ActiveTexture,          "glActiveTexture");
    LOAD_FUNC(gl_GenVertexArrays,        "glGenVertexArrays");
    LOAD_FUNC(gl_DeleteVertexArrays,     "glDeleteVertexArrays");
    LOAD_FUNC(gl_BindVertexArray,        "glBindVertexArray");
    LOAD_FUNC(gl_DrawArrays,            "glDrawArrays");
    // Instancing（GL 3.1+ 核心 / ARB_instanced_arrays）；驱动不支持时为 NULL →
    //   gl_loader_init 返回值非 0，调用方会 LOG(FATAL)（见 Init 处）。
    LOAD_FUNC(gl_DrawArraysInstanced,   "glDrawArraysInstanced");
    LOAD_FUNC(gl_DrawElementsInstanced, "glDrawElementsInstanced");
    LOAD_FUNC(gl_VertexAttribDivisor,   "glVertexAttribDivisor");
    LOAD_FUNC(gl_TexSubImage2D,         "glTexSubImage2D");
    LOAD_FUNC(gl_TexSubImage3D,         "glTexSubImage3D");
    LOAD_FUNC(gl_GetError,              "glGetError");
    LOAD_FUNC(gl_PushAttrib,            "glPushAttrib");
    LOAD_FUNC(gl_PopAttrib,             "glPopAttrib");
    LOAD_FUNC(gl_BlendEquation,         "glBlendEquation");
    LOAD_FUNC(gl_BlendFunci,            "glBlendFunci");
    // GL timer query（GL 3.3 核心 / ARB_timer_query）
    LOAD_FUNC(gl_GenQueries,            "glGenQueries");
    LOAD_FUNC(gl_DeleteQueries,         "glDeleteQueries");
    LOAD_FUNC(gl_BeginQuery,            "glBeginQuery");
    LOAD_FUNC(gl_EndQuery,              "glEndQuery");
    LOAD_FUNC(gl_GetQueryObjectuiv,     "glGetQueryObjectuiv");
    return 0;
}

// Define storage for function pointers
#define DEFINE_PTR(type, name) type name = NULL
DEFINE_PTR(GL_GenBuffers,             gl_GenBuffers);
DEFINE_PTR(GL_DeleteBuffers,          gl_DeleteBuffers);
DEFINE_PTR(GL_BindBuffer,             gl_BindBuffer);
DEFINE_PTR(GL_BufferData,             gl_BufferData);
DEFINE_PTR(GL_BufferSubData,          gl_BufferSubData);
DEFINE_PTR(GL_CreateShader,           gl_CreateShader);
DEFINE_PTR(GL_ShaderSource,           gl_ShaderSource);
DEFINE_PTR(GL_CompileShader,          gl_CompileShader);
DEFINE_PTR(GL_GetShaderiv,            gl_GetShaderiv);
DEFINE_PTR(GL_GetShaderInfoLog,       gl_GetShaderInfoLog);
DEFINE_PTR(GL_CreateProgram,          gl_CreateProgram);
DEFINE_PTR(GL_AttachShader,           gl_AttachShader);
DEFINE_PTR(GL_LinkProgram,            gl_LinkProgram);
DEFINE_PTR(GL_GetProgramiv,           gl_GetProgramiv);
DEFINE_PTR(GL_GetProgramInfoLog,      gl_GetProgramInfoLog);
DEFINE_PTR(GL_DeleteShader,           gl_DeleteShader);
DEFINE_PTR(GL_DeleteProgram,          gl_DeleteProgram);
DEFINE_PTR(GL_UseProgram,             gl_UseProgram);
DEFINE_PTR(GL_GetUniformLocation,     gl_GetUniformLocation);
DEFINE_PTR(GL_Uniform2f,              gl_Uniform2f);
DEFINE_PTR(GL_Uniform2i,              gl_Uniform2i);
DEFINE_PTR(GL_Uniform1iv,             gl_Uniform1iv);
DEFINE_PTR(GL_Uniform2iv,             gl_Uniform2iv);
DEFINE_PTR(GL_Uniform1f,              gl_Uniform1f);
DEFINE_PTR(GL_Uniform1fv,             gl_Uniform1fv);
DEFINE_PTR(GL_Uniform3f,              gl_Uniform3f);
DEFINE_PTR(GL_Uniform4f,              gl_Uniform4f);
DEFINE_PTR(GL_GenFramebuffers,        gl_GenFramebuffers);
DEFINE_PTR(GL_DeleteFramebuffers,     gl_DeleteFramebuffers);
DEFINE_PTR(GL_BindFramebuffer,        gl_BindFramebuffer);
DEFINE_PTR(GL_FramebufferTexture2D,   gl_FramebufferTexture2D);
DEFINE_PTR(GL_FramebufferTexture3D,   gl_FramebufferTexture3D);
DEFINE_PTR(GL_CheckFramebufferStatus, gl_CheckFramebufferStatus);
DEFINE_PTR(GL_GenRenderbuffers,        gl_GenRenderbuffers);
DEFINE_PTR(GL_DeleteRenderbuffers,     gl_DeleteRenderbuffers);
DEFINE_PTR(GL_BindRenderbuffer,        gl_BindRenderbuffer);
DEFINE_PTR(GL_RenderbufferStorage,     gl_RenderbufferStorage);
DEFINE_PTR(GL_FramebufferRenderbuffer, gl_FramebufferRenderbuffer);
DEFINE_PTR(GL_GenTextures,            gl_GenTextures);
DEFINE_PTR(GL_DeleteTextures,         gl_DeleteTextures);
DEFINE_PTR(GL_BindTexture,            gl_BindTexture);
DEFINE_PTR(GL_TexImage2D,             gl_TexImage2D);
DEFINE_PTR(GL_TexImage3D,             gl_TexImage3D);
DEFINE_PTR(GL_TexParameteri,          gl_TexParameteri);
DEFINE_PTR(GL_GenerateMipmap,         gl_GenerateMipmap);
DEFINE_PTR(GL_BlitFramebuffer,        gl_BlitFramebuffer);
DEFINE_PTR(GL_DrawBuffers,            gl_DrawBuffers);
DEFINE_PTR(GL_ClearBufferfv,          gl_ClearBufferfv);
DEFINE_PTR(GL_ReadBuffer,             gl_ReadBuffer);
DEFINE_PTR(GL_DrawBuffer,             gl_DrawBuffer);
DEFINE_PTR(GL_EnableVertexAttribArray, gl_EnableVertexAttribArray);
DEFINE_PTR(GL_DisableVertexAttribArray, gl_DisableVertexAttribArray);
DEFINE_PTR(GL_VertexAttribPointer,    gl_VertexAttribPointer);
DEFINE_PTR(GL_VertexAttribIPointer,   gl_VertexAttribIPointer);
DEFINE_PTR(GL_Uniform1i,              gl_Uniform1i);
DEFINE_PTR(GL_ActiveTexture,          gl_ActiveTexture);
DEFINE_PTR(GL_UniformMatrix4fv,       gl_UniformMatrix4fv);
DEFINE_PTR(GL_UniformMatrix3fv,       gl_UniformMatrix3fv);
DEFINE_PTR(GL_GenVertexArrays,        gl_GenVertexArrays);
DEFINE_PTR(GL_DeleteVertexArrays,     gl_DeleteVertexArrays);
DEFINE_PTR(GL_BindVertexArray,        gl_BindVertexArray);
DEFINE_PTR(GL_DrawArrays,            gl_DrawArrays);
DEFINE_PTR(GL_DrawArraysInstanced,   gl_DrawArraysInstanced);
DEFINE_PTR(GL_DrawElementsInstanced, gl_DrawElementsInstanced);
DEFINE_PTR(GL_VertexAttribDivisor,   gl_VertexAttribDivisor);
DEFINE_PTR(GL_TexSubImage2D,         gl_TexSubImage2D);
DEFINE_PTR(GL_TexSubImage3D,         gl_TexSubImage3D);
DEFINE_PTR(GL_GetError,              gl_GetError);
DEFINE_PTR(GL_PushAttrib,            gl_PushAttrib);
DEFINE_PTR(GL_PopAttrib,             gl_PopAttrib);
DEFINE_PTR(GL_BlendEquation,         gl_BlendEquation);
DEFINE_PTR(GL_BlendFunci,            gl_BlendFunci);
DEFINE_PTR(GL_GenQueries,            gl_GenQueries);
DEFINE_PTR(GL_DeleteQueries,         gl_DeleteQueries);
DEFINE_PTR(GL_BeginQuery,            gl_BeginQuery);
DEFINE_PTR(GL_EndQuery,              gl_EndQuery);
DEFINE_PTR(GL_GetQueryObjectuiv,     gl_GetQueryObjectuiv);
