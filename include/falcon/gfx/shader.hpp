#pragma once

#include "falcon/gfx/gl.hpp"

#include <string>
#include <utility>
#include <vector>

namespace falcon {

class ShaderProgram {
public:
    ShaderProgram() = default;
    ShaderProgram(const char* name, const char* vertexSource, const char* fragmentSource);
    ~ShaderProgram();

    ShaderProgram(const ShaderProgram&) = delete;
    ShaderProgram& operator=(const ShaderProgram&) = delete;
    ShaderProgram(ShaderProgram&& other) noexcept;
    ShaderProgram& operator=(ShaderProgram&& other) noexcept;

    void use() const;
    [[nodiscard]] gl::GLint uniform(const char* name) const;

private:
    gl::GLuint id_ = 0;
};

// GLSL 3.30 -> 1.40 compatibility for OpenGL 3.1/3.2 drivers: strips layout(location=...)
// qualifiers and records the bindings so they can be applied with glBindAttribLocation and
// glBindFragDataLocation before linking. On a 3.3+ context the source is left untouched.
struct ShaderBindings {
    std::vector<std::pair<gl::GLuint, std::string>> attributes;
    std::vector<std::pair<gl::GLuint, std::string>> fragmentOutputs;
};
std::string prepareShaderSource(gl::GLenum type, const std::string& source, ShaderBindings& bindings);
void bindShaderLocations(gl::GLuint program, const ShaderBindings& vertex, const ShaderBindings& fragment);

}  // namespace falcon
