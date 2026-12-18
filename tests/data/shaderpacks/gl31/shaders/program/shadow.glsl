#ifdef VERTEX_SHADER
void main() {
    gl_Position = ftransform();
}
#endif
#ifdef FRAGMENT_SHADER
uniform sampler2DShadow shadowtex0;
void main() {
    gl_FragData[0] = vec4(shadow2D(shadowtex0, vec3(0.5)).r);
}
#endif
