#ifdef VERTEX_SHADER
varying vec2 texcoord;
varying vec4 tint;
void main() {
    texcoord = gl_MultiTexCoord0.xy;
    tint = gl_Color;
    gl_Position = ftransform();
}
#endif
#ifdef FRAGMENT_SHADER
varying vec2 texcoord;
varying vec4 tint;
uniform sampler2D tex;
/* DRAWBUFFERS:03 */
void main() {
    vec4 c = texture2D(tex, texcoord) * tint;
    gl_FragData[0] = c;
    gl_FragData[1] = vec4(alphaTestRef);
}
#endif
