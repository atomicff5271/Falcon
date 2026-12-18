#ifdef FRAGMENT_SHADER
in vec2 texCoord;
void main() {
    vec4 c = texture2D(colortex0, texCoord);
    c += textureLod(colortex0, texCoord, 0.0) * 0.001;
    gl_FragColor = c;
}
#endif
