#include "falcon/gfx/shader.hpp"

#include <regex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace falcon {
namespace {

std::string replaceAll(std::string source, const std::string& from, const std::string& to) {
    std::size_t pos = 0;
    while ((pos = source.find(from, pos)) != std::string::npos) {
        source.replace(pos, from.size(), to);
        pos += to.size();
    }
    return source;
}

gl::GLuint compile(gl::GLenum type, const char* source, const char* name) {
    const gl::GLuint shader = gl::CreateShader(type);
    gl::ShaderSource(shader, 1, &source, nullptr);
    gl::CompileShader(shader);

    gl::GLint ok = 0;
    gl::GetShaderiv(shader, gl::COMPILE_STATUS, &ok);
    if (ok == 0) {
        gl::GLint len = 0;
        gl::GetShaderiv(shader, gl::INFO_LOG_LENGTH, &len);
        std::vector<char> log(static_cast<std::size_t>(len > 1 ? len : 1));
        gl::GetShaderInfoLog(shader, len, nullptr, log.data());
        gl::DeleteShader(shader);
        throw std::runtime_error(std::string("shader '") + name + "' failed to compile: " +
                                 log.data());
    }
    return shader;
}

}  // namespace

std::string prepareShaderSource(gl::GLenum type, const std::string& source, ShaderBindings& bindings) {
    if (gl::contextAtLeast(3, 3)) return source;
    std::string text = replaceAll(replaceAll(source, "#version 330 core", "#version 140"), "#version 150 core", "#version 140");
    if (text.find("#version 140") == std::string::npos) text = replaceAll(text, "#version 330", "#version 140");
    static const std::regex layoutRe(R"(layout\s*\(\s*location\s*=\s*([0-9]+)\s*\)\s*)");
    static const std::regex attrNameRe(R"((?:^|\s)in\s+[A-Za-z0-9_]+\s+([A-Za-z_][A-Za-z0-9_]*))");
    static const std::regex outNameRe(R"((?:^|\s)out\s+[A-Za-z0-9_]+\s+([A-Za-z_][A-Za-z0-9_]*)\s*;)");
    std::istringstream in(text);
    std::ostringstream out;
    std::string line;
    bool haveFragmentOutput = false;
    while (std::getline(in, line)) {
        std::smatch match;
        if (std::regex_search(line, match, layoutRe)) {
            const auto location = static_cast<gl::GLuint>(std::stoul(match[1].str()));
            const std::string rest = match.suffix().str();
            std::smatch nameMatch;
            if (std::regex_search(rest, nameMatch, attrNameRe)) {
                bindings.attributes.emplace_back(location, nameMatch[1].str());
            } else if (type == gl::FRAGMENT_SHADER && !haveFragmentOutput && std::regex_search(rest, nameMatch, outNameRe)) {
                bindings.fragmentOutputs.emplace_back(location, nameMatch[1].str());
                haveFragmentOutput = true;
            }
            line = std::regex_replace(line, layoutRe, "", std::regex_constants::format_first_only);
        } else if (type == gl::FRAGMENT_SHADER && !haveFragmentOutput && line.find("//") == std::string::npos) {
            std::smatch nameMatch;
            if (std::regex_search(line, nameMatch, outNameRe)) {
                bindings.fragmentOutputs.emplace_back(0u, nameMatch[1].str());
                haveFragmentOutput = true;
            }
        }
        out << line << '\n';
    }
    return out.str();
}

void bindShaderLocations(gl::GLuint program, const ShaderBindings& vertex, const ShaderBindings& fragment) {
    if (gl::contextAtLeast(3, 3)) return;
    for (const auto& [location, name] : vertex.attributes) gl::BindAttribLocation(program, location, name.c_str());
    for (const auto& [location, name] : fragment.fragmentOutputs) gl::BindFragDataLocation(program, location, name.c_str());
}

ShaderProgram::ShaderProgram(const char* name, const char* vertexSource,
                             const char* fragmentSource) {
    ShaderBindings vertexBindings;
    ShaderBindings fragmentBindings;
    const std::string vertex = prepareShaderSource(gl::VERTEX_SHADER, vertexSource, vertexBindings);
    const std::string fragment = prepareShaderSource(gl::FRAGMENT_SHADER, fragmentSource, fragmentBindings);
    const gl::GLuint vs = compile(gl::VERTEX_SHADER, vertex.c_str(), name);
    const gl::GLuint fs = compile(gl::FRAGMENT_SHADER, fragment.c_str(), name);

    id_ = gl::CreateProgram();
    gl::AttachShader(id_, vs);
    gl::AttachShader(id_, fs);
    bindShaderLocations(id_, vertexBindings, fragmentBindings);
    gl::LinkProgram(id_);
    gl::DeleteShader(vs);
    gl::DeleteShader(fs);

    gl::GLint ok = 0;
    gl::GetProgramiv(id_, gl::LINK_STATUS, &ok);
    if (ok == 0) {
        gl::GLint len = 0;
        gl::GetProgramiv(id_, gl::INFO_LOG_LENGTH, &len);
        std::vector<char> log(static_cast<std::size_t>(len > 1 ? len : 1));
        gl::GetProgramInfoLog(id_, len, nullptr, log.data());
        gl::DeleteProgram(id_);
        id_ = 0;
        throw std::runtime_error(std::string("shader '") + name + "' failed to link: " +
                                 log.data());
    }
}

ShaderProgram::~ShaderProgram() {
    if (id_ != 0) gl::DeleteProgram(id_);
}

ShaderProgram::ShaderProgram(ShaderProgram&& other) noexcept : id_(std::exchange(other.id_, 0)) {}

ShaderProgram& ShaderProgram::operator=(ShaderProgram&& other) noexcept {
    if (this != &other) {
        if (id_ != 0) gl::DeleteProgram(id_);
        id_ = std::exchange(other.id_, 0);
    }
    return *this;
}

void ShaderProgram::use() const { gl::UseProgram(id_); }

gl::GLint ShaderProgram::uniform(const char* name) const {
    return gl::GetUniformLocation(id_, name);
}

}  // namespace falcon
