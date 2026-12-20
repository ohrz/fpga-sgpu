/* -----------------------------------------------------------------------------
 * File       : gl_float.c
 * Project    : Simple GPU (vhdl-sgpu)
 * Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
 * Company    : OHRZ
 * Created    : 2026-11-29
 * Description: Float API of OpenGL ES 1.1 Common (build switch
 *              SGPUGL_FLOAT_API): each function converts its values to
 *              GLfixed (round to nearest, saturated) and calls the fixed
 *              function of the Common-Lite profile. Thus the result is the
 *              result of the x functions with the rounded values, the same
 *              on each target. GL_FLOAT arrays are converted in the vertex
 *              fetch (gl_draw.c).
 * -------------------------------------------------------------------------- */
#include "gl_internal.h"

#ifdef SGPUGL_FLOAT_API

static GLfixed X(GLfloat f)
{
    double v = (double)f * 65536.0;
    if (v >= 2147483647.0)
        return INT32_MAX;
    if (v <= -2147483648.0)
        return INT32_MIN;
    /* |v| + 0.5 < 2^31 + 1: a conversion to 32 bits (to int64 it is a library call on the A9) */
    return v >= 0 ? (GLfixed)(uint32_t)(v + 0.5) : (GLfixed)(0u - (uint32_t)(-v + 0.5));
}

static void Xv(const GLfloat *f, GLfixed *x, int n)
{
    for (int i = 0; i < n; i++)
        x[i] = X(f[i]);
}

static float F(GLfixed x) { return (float)((double)x / 65536.0); }

/* number of values of a light, material or fog parameter */
static int nvals(GLenum p)
{
    switch (p) {
    case GL_AMBIENT: case GL_DIFFUSE: case GL_SPECULAR: case GL_POSITION: case GL_EMISSION:
    case GL_AMBIENT_AND_DIFFUSE: case GL_LIGHT_MODEL_AMBIENT: case GL_FOG_COLOR:
        return 4;
    case GL_SPOT_DIRECTION: case GL_POINT_DISTANCE_ATTENUATION:
        return 3;
    default:
        return 1;
    }
}

GL_API void GL_APIENTRY glAlphaFunc(GLenum func, GLfloat ref) { glAlphaFuncx(func, X(ref)); }
GL_API void GL_APIENTRY glClearColor(GLfloat r, GLfloat g, GLfloat b, GLfloat a) { glClearColorx(X(r), X(g), X(b), X(a)); }
GL_API void GL_APIENTRY glClearDepthf(GLfloat d) { glClearDepthx(X(d)); }
GL_API void GL_APIENTRY glClipPlanef(GLenum p, const GLfloat *eqn)
{
    GLfixed x[4];
    Xv(eqn, x, 4);
    glClipPlanex(p, x);
}
GL_API void GL_APIENTRY glGetClipPlanef(GLenum plane, GLfloat *equation)
{
    GLfixed x[4] = { 0, 0, 0, 0 };
    glGetClipPlanex(plane, x);
    for (int i = 0; i < 4; i++)
        equation[i] = F(x[i]);
}
GL_API void GL_APIENTRY glColor4f(GLfloat r, GLfloat g, GLfloat b, GLfloat a) { glColor4x(X(r), X(g), X(b), X(a)); }
GL_API void GL_APIENTRY glDepthRangef(GLfloat n, GLfloat f) { glDepthRangex(X(n), X(f)); }
GL_API void GL_APIENTRY glFogf(GLenum pname, GLfloat param)
{
    glFogx(pname, pname == GL_FOG_MODE ? (GLfixed)param : X(param));
}
GL_API void GL_APIENTRY glFogfv(GLenum pname, const GLfloat *params)
{
    GLfixed x[4];
    if (pname == GL_FOG_MODE)
        x[0] = (GLfixed)params[0];
    else
        Xv(params, x, nvals(pname));
    glFogxv(pname, x);
}
GL_API void GL_APIENTRY glFrustumf(GLfloat l, GLfloat r, GLfloat b, GLfloat t, GLfloat n, GLfloat f)
{
    glFrustumx(X(l), X(r), X(b), X(t), X(n), X(f));
}
GL_API void GL_APIENTRY glOrthof(GLfloat l, GLfloat r, GLfloat b, GLfloat t, GLfloat n, GLfloat f)
{
    glOrthox(X(l), X(r), X(b), X(t), X(n), X(f));
}
GL_API void GL_APIENTRY glGetLightfv(GLenum light, GLenum pname, GLfloat *params)
{
    GLfixed x[4] = { 0, 0, 0, 0 };
    glGetLightxv(light, pname, x);
    for (int i = 0; i < nvals(pname); i++)
        params[i] = F(x[i]);
}
GL_API void GL_APIENTRY glGetMaterialfv(GLenum face, GLenum pname, GLfloat *params)
{
    GLfixed x[4] = { 0, 0, 0, 0 };
    glGetMaterialxv(face, pname, x);
    for (int i = 0; i < nvals(pname); i++)
        params[i] = F(x[i]);
}
GL_API void GL_APIENTRY glGetTexEnvfv(GLenum target, GLenum pname, GLfloat *params)
{
    GLfixed x = 0;
    glGetTexEnvxv(target, pname, &x);
    params[0] = (GLfloat)x;
}
GL_API void GL_APIENTRY glGetTexParameterfv(GLenum target, GLenum pname, GLfloat *params)
{
    GLfixed x = 0;
    glGetTexParameterxv(target, pname, &x);
    params[0] = (GLfloat)x;
}
GL_API void GL_APIENTRY glLightModelf(GLenum pname, GLfloat param) { glLightModelx(pname, X(param)); }
GL_API void GL_APIENTRY glLightModelfv(GLenum pname, const GLfloat *params)
{
    GLfixed x[4];
    Xv(params, x, nvals(pname));
    glLightModelxv(pname, x);
}
GL_API void GL_APIENTRY glLightf(GLenum light, GLenum pname, GLfloat param) { glLightx(light, pname, X(param)); }
GL_API void GL_APIENTRY glLightfv(GLenum light, GLenum pname, const GLfloat *params)
{
    GLfixed x[4];
    Xv(params, x, nvals(pname));
    glLightxv(light, pname, x);
}
GL_API void GL_APIENTRY glLineWidth(GLfloat width) { glLineWidthx(X(width)); }
GL_API void GL_APIENTRY glLoadMatrixf(const GLfloat *m)
{
    GLfixed x[16];
    Xv(m, x, 16);
    glLoadMatrixx(x);
}
GL_API void GL_APIENTRY glMultMatrixf(const GLfloat *m)
{
    GLfixed x[16];
    Xv(m, x, 16);
    glMultMatrixx(x);
}
GL_API void GL_APIENTRY glMaterialf(GLenum face, GLenum pname, GLfloat param) { glMaterialx(face, pname, X(param)); }
GL_API void GL_APIENTRY glMaterialfv(GLenum face, GLenum pname, const GLfloat *params)
{
    GLfixed x[4];
    Xv(params, x, nvals(pname));
    glMaterialxv(face, pname, x);
}
GL_API void GL_APIENTRY glMultiTexCoord4f(GLenum target, GLfloat s, GLfloat t, GLfloat r, GLfloat q)
{
    glMultiTexCoord4x(target, X(s), X(t), X(r), X(q));
}
GL_API void GL_APIENTRY glNormal3f(GLfloat nx, GLfloat ny, GLfloat nz) { glNormal3x(X(nx), X(ny), X(nz)); }
/* a point size or threshold: a negative value that rounds to 0 stays negative (GL_INVALID_VALUE) */
static GLfixed Xsize(GLfloat f)
{
    const GLfixed x = X(f);
    return f < 0 && x == 0 ? -1 : x;
}
GL_API void GL_APIENTRY glPointParameterf(GLenum pname, GLfloat param) { glPointParameterx(pname, Xsize(param)); }
GL_API void GL_APIENTRY glPointParameterfv(GLenum pname, const GLfloat *params)
{
    GLfixed x[4];
    if (pname == GL_POINT_DISTANCE_ATTENUATION)
        Xv(params, x, 3);
    else
        x[0] = Xsize(params[0]);
    glPointParameterxv(pname, x);
}
GL_API void GL_APIENTRY glPointSize(GLfloat size) { glPointSizex(X(size)); }
GL_API void GL_APIENTRY glPolygonOffset(GLfloat factor, GLfloat units) { glPolygonOffsetx(X(factor), X(units)); }
GL_API void GL_APIENTRY glRotatef(GLfloat angle, GLfloat x, GLfloat y, GLfloat z) { glRotatex(X(angle), X(x), X(y), X(z)); }
GL_API void GL_APIENTRY glScalef(GLfloat x, GLfloat y, GLfloat z) { glScalex(X(x), X(y), X(z)); }
GL_API void GL_APIENTRY glTranslatef(GLfloat x, GLfloat y, GLfloat z) { glTranslatex(X(x), X(y), X(z)); }
GL_API void GL_APIENTRY glTexEnvf(GLenum target, GLenum pname, GLfloat param) { glTexEnvx(target, pname, (GLfixed)param); }
GL_API void GL_APIENTRY glTexEnvfv(GLenum target, GLenum pname, const GLfloat *params)
{
    GLfixed x = (GLfixed)params[0];
    glTexEnvxv(target, pname, &x);
}
GL_API void GL_APIENTRY glTexParameterf(GLenum target, GLenum pname, GLfloat param)
{
    glTexParameterx(target, pname, (GLfixed)param);
}
GL_API void GL_APIENTRY glTexParameterfv(GLenum target, GLenum pname, const GLfloat *params)
{
    GLfixed x = (GLfixed)params[0];
    glTexParameterxv(target, pname, &x);
}

#endif /* SGPUGL_FLOAT_API */
