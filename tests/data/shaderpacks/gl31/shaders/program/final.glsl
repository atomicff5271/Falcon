#ifdef FRAGMENT_SHADER
in vec2 texCoord;
layout(location = 0) out vec4 fragColor;
void main() {
    fragColor = texture2D(colortex0, texCoord);
}
#endif
