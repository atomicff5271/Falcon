#include "falcon/shaderpacks/iris_uniforms.hpp"

#include "falcon/gfx/iris_pipeline.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <map>
#include <vector>

namespace falcon {
namespace {

constexpr double kPi = 3.14159265358979323846;

bool identStart(char c) { return std::isalpha(static_cast<unsigned char>(c)) != 0 || c == '_'; }
bool identChar(char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_' || c == '.'; }

// A name Falcon has no value for: a block or biome id the pack compares against (BIOME_DESERT), or
// an option of the pack. It is given a value no real id has, so `in(biome, BIOME_DESERT)` is false
// for a missing id instead of true (`biome` is 0 here: Falcon's levels are one biome-less world).
double constantOf(const std::string& name) {
    unsigned int hash = 2166136261u;
    for (const char c : name) {
        hash ^= static_cast<unsigned char>(c);
        hash *= 16777619u;
    }
    return -static_cast<double>(hash % 100000u) - 1.0;
}

struct Variables {
    std::map<std::string, double> named;

    [[nodiscard]] double get(const std::string& name) const {
        const auto it = named.find(name);
        if (it != named.end()) return it->second;
        if (name == "true") return 1.0;
        if (name == "false") return 0.0;
        if (name == "PI" || name == "pi") return kPi;
        if (name == "TAU") return kPi * 2.0;
        return identStart(name[0]) && std::isupper(static_cast<unsigned char>(name[0])) != 0 ? constantOf(name) : 0.0;
    }
};

struct Parser {
    const std::string& text;
    const Variables& variables;
    std::size_t pos = 0;

    void skip() {
        while (pos < text.size() && std::isspace(static_cast<unsigned char>(text[pos])) != 0) ++pos;
    }

    bool accept(char c) {
        skip();
        if (pos < text.size() && text[pos] == c) {
            ++pos;
            return true;
        }
        return false;
    }

    bool acceptText(const char* word) {
        skip();
        const std::size_t length = std::char_traits<char>::length(word);
        if (text.compare(pos, length, word) != 0) return false;
        // (not the beginning of a longer name: `or` of `order`)
        const std::size_t after = pos + length;
        if (after < text.size() && identChar(text[after])) return false;
        pos = after;
        return true;
    }

    double expression();
    double comparison();
    double additive();
    double multiplicative();
    double unary();
    double primary();
};

double callFunction(const std::string& name, const std::vector<double>& args);

double Parser::expression() {
    double value = comparison();
    if (accept('?')) {  // (cond ? a : b, which packs write as if(cond, a, b))
        const double whenTrue = expression();
        accept(':');
        const double whenFalse = expression();
        return value != 0.0 ? whenTrue : whenFalse;
    }
    return value;
}

double Parser::comparison() {
    double left = additive();
    while (true) {
        skip();
        if (acceptText("<=")) {
            left = left <= additive() ? 1.0 : 0.0;
        } else if (acceptText(">=")) {
            left = left >= additive() ? 1.0 : 0.0;
        } else if (acceptText("==")) {
            left = left == additive() ? 1.0 : 0.0;
        } else if (acceptText("!=")) {
            left = left != additive() ? 1.0 : 0.0;
        } else if (acceptText("<")) {
            left = left < additive() ? 1.0 : 0.0;
        } else if (acceptText(">")) {
            left = left > additive() ? 1.0 : 0.0;
        } else if (acceptText("&&") || acceptText("and")) {
            const double right = comparison();
            left = left != 0.0 && right != 0.0 ? 1.0 : 0.0;
        } else if (acceptText("||") || acceptText("or")) {
            const double right = comparison();
            left = left != 0.0 || right != 0.0 ? 1.0 : 0.0;
        } else {
            return left;
        }
    }
}

double Parser::additive() {
    double left = multiplicative();
    while (true) {
        skip();
        if (accept('+')) {
            left += multiplicative();
        } else if (accept('-')) {
            left -= multiplicative();
        } else {
            return left;
        }
    }
}

double Parser::multiplicative() {
    double left = unary();
    while (true) {
        skip();
        if (accept('*')) {
            left *= unary();
        } else if (accept('/')) {
            const double right = unary();
            left = right == 0.0 ? 0.0 : left / right;
        } else if (accept('%')) {
            const double right = unary();
            left = right == 0.0 ? 0.0 : std::fmod(left, right);
        } else {
            return left;
        }
    }
}

double Parser::unary() {
    skip();
    if (accept('-')) return -unary();
    if (accept('+')) return unary();
    if (accept('!')) return unary() == 0.0 ? 1.0 : 0.0;
    return primary();
}

double Parser::primary() {
    skip();
    if (pos >= text.size()) return 0.0;
    const char c = text[pos];
    if (c == '(') {
        ++pos;
        const double value = expression();
        accept(')');
        return value;
    }
    if (std::isdigit(static_cast<unsigned char>(c)) != 0 || (c == '.' && pos + 1 < text.size())) {
        char* end = nullptr;
        const double value = std::strtod(text.c_str() + pos, &end);
        if (end == nullptr || end == text.c_str() + pos) {
            ++pos;
            return 0.0;
        }
        pos = static_cast<std::size_t>(end - text.c_str());
        return value;
    }
    if (identStart(c)) {
        std::size_t end = pos;
        while (end < text.size() && identChar(text[end])) ++end;
        const std::string name = text.substr(pos, end - pos);
        pos = end;
        if (accept('(')) {
            std::vector<double> args;
            if (!accept(')')) {
                do {
                    args.push_back(expression());
                } while (accept(','));
                accept(')');
            }
            return callFunction(name, args);
        }
        return variables.get(name);
    }
    ++pos;
    return 0.0;
}

double callFunction(const std::string& name, const std::vector<double>& args) {
    const auto arg = [&args](std::size_t index) { return index < args.size() ? args[index] : 0.0; };
    if (name == "if") return arg(0) != 0.0 ? arg(1) : arg(2);
    if (name == "in") {
        for (std::size_t i = 1; i < args.size(); ++i) {
            if (args[i] == arg(0)) return 1.0;
        }
        return 0.0;
    }
    // (Iris fades a value in and out over `fadeUp`/`fadeDown` frames; without the history of the
    // frames before this one, the value it is heading for is the value it has. A leading frame-id
    // argument is optional: smooth(3, value, up, down) as BSL writes it, or smooth(value, up, down).)
    if (name == "smooth") return args.size() >= 4 ? arg(1) : arg(0);
    if (name == "fmod") return arg(1) == 0.0 ? 0.0 : std::fmod(arg(0), arg(1));
    if (name == "clamp") return std::clamp(arg(0), arg(1), arg(2));
    if (name == "min") return std::min(arg(0), arg(1));
    if (name == "max") return std::max(arg(0), arg(1));
    if (name == "abs") return std::fabs(arg(0));
    if (name == "sign") return arg(0) > 0.0 ? 1.0 : (arg(0) < 0.0 ? -1.0 : 0.0);
    if (name == "floor") return std::floor(arg(0));
    if (name == "ceil") return std::ceil(arg(0));
    if (name == "round") return std::round(arg(0));
    if (name == "fract" || name == "frac") return arg(0) - std::floor(arg(0));
    if (name == "mod") return arg(1) == 0.0 ? 0.0 : std::fmod(arg(0), arg(1));
    if (name == "sin") return std::sin(arg(0));
    if (name == "cos") return std::cos(arg(0));
    if (name == "tan") return std::tan(arg(0));
    if (name == "asin") return std::asin(arg(0));
    if (name == "acos") return std::acos(arg(0));
    if (name == "atan") return std::atan(arg(0));
    if (name == "atan2") return std::atan2(arg(0), arg(1));
    if (name == "sqrt") return arg(0) <= 0.0 ? 0.0 : std::sqrt(arg(0));
    if (name == "pow") return std::pow(arg(0), arg(1));
    if (name == "exp") return std::exp(arg(0));
    if (name == "exp2") return std::exp2(arg(0));
    if (name == "log") return arg(0) <= 0.0 ? 0.0 : std::log(arg(0));
    if (name == "log2") return arg(0) <= 0.0 ? 0.0 : std::log2(arg(0));
    if (name == "radians") return arg(0) * kPi / 180.0;
    if (name == "degrees") return arg(0) * 180.0 / kPi;
    if (name == "step") return arg(0) <= arg(1) ? 1.0 : 0.0;
    if (name == "smoothstep") {
        if (arg(0) == arg(1)) return arg(2) >= arg(1) ? 1.0 : 0.0;
        const double t = std::clamp((arg(2) - arg(0)) / (arg(1) - arg(0)), 0.0, 1.0);
        return t * t * (3.0 - 2.0 * t);
    }
    if (name == "mix") return arg(0) + (arg(1) - arg(0)) * arg(2);
    if (name == "equals") return arg(0) == arg(1) ? 1.0 : 0.0;
    if (name == "not") return arg(0) == 0.0 ? 1.0 : 0.0;
    if (name == "and") return arg(0) != 0.0 && arg(1) != 0.0 ? 1.0 : 0.0;
    if (name == "or") return arg(0) != 0.0 || arg(1) != 0.0 ? 1.0 : 0.0;
    if (name == "xor") return (arg(0) != 0.0) != (arg(1) != 0.0) ? 1.0 : 0.0;
    if (name == "between") return arg(0) >= arg(1) && arg(0) <= arg(2) ? 1.0 : 0.0;
    return 0.0;  // (a function this build does not know: 0 rather than a broken frame)
}

std::string trim(std::string text) {
    const std::size_t first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    const std::size_t last = text.find_last_not_of(" \t\r\n");
    return text.substr(first, last - first + 1);
}

// The variables the pack's expressions are given before the pack's own: the game's version, Iris,
// and the dimension. (What IrisFrame carries is added by evaluateIrisValues.)
Variables baseVariables() {
    Variables variables;
    variables.named["MC_VERSION"] = 260300;  // (Minecraft 26.3)
    variables.named["MC_GL_VERSION"] = 330;
    variables.named["MC_GLSL_VERSION"] = 330;
    variables.named["IS_IRIS"] = 1;
    variables.named["IRIS_VERSION"] = 11105;
    variables.named["OVERWORLD"] = 1;
    return variables;
}

}  // namespace

double evaluateIrisExpression(const std::string& expression, const std::vector<std::pair<std::string, double>>& variables) {
    Variables named = baseVariables();
    for (const auto& [name, value] : variables) named.named[name] = value;
    Parser parser{expression, named};
    return parser.expression();
}

std::vector<std::array<double, 4>> evaluateIrisValues(const std::vector<IrisComputedValue>& values, const IrisFrame& frame) {
    Variables variables = baseVariables();
    const auto set = [&variables](const std::string& name, double value) { variables.named[name] = value; };
    set("worldTime", frame.worldTime);
    set("worldDay", frame.worldDay);
    // (the 0..1 day Iris gives the shaders: what sunAngle is in the programs themselves)
    set("sunAngle", frame.sunAngle / 6.2831853f);
    // (the light that casts the shadows keeps going through the night: OptiFine's shadowAngle)
    set("shadowAngle", frame.sunAngle / 6.2831853f);
    set("frameCounter", frame.frameCounter);
    set("frameTime", frame.frameTime);
    set("frameTimeCounter", frame.time);
    set("rainStrength", frame.rainStrength);
    set("wetness", frame.wetness);
    set("thunderStrength", 0.0);
    set("blindness", 0.0);
    set("nightVision", 0.0);
    set("screenBrightness", 1.0);
    set("darknessFactor", 0.0);
    set("darknessLightFactor", 0.0);
    set("centerDepthSmooth", 1.0);
    set("isEyeInWater", frame.eyeInWater ? 1.0 : 0.0);
    set("moonPhase", 0.0);
    set("near", frame.nearPlane);
    set("far", frame.farPlane);
    set("viewWidth", frame.viewWidth);
    set("viewHeight", frame.viewHeight);
    set("aspectRatio", frame.viewHeight > 0.0f ? static_cast<double>(frame.viewWidth) / static_cast<double>(frame.viewHeight) : 1.0);
    set("cameraPosition.x", frame.camera[0]);
    set("cameraPosition.y", frame.camera[1]);
    set("cameraPosition.z", frame.camera[2]);
    set("previousCameraPosition.x", frame.camera[0]);
    set("previousCameraPosition.y", frame.camera[1]);
    set("previousCameraPosition.z", frame.camera[2]);
    set("fogColor.r", frame.fogColor[0]);
    set("fogColor.g", frame.fogColor[1]);
    set("fogColor.b", frame.fogColor[2]);
    set("skyColor.r", frame.skyColor[0]);
    set("skyColor.g", frame.skyColor[1]);
    set("skyColor.b", frame.skyColor[2]);
    set("eyeBrightness.x", frame.eyeBlockLight * 16.0);
    set("eyeBrightness.y", frame.eyeSkyLight * 16.0);
    set("eyeBrightnessSmooth.x", frame.eyeBlockLight * 16.0);
    set("eyeBrightnessSmooth.y", frame.eyeSkyLight * 16.0);
    set("heldBlockLightValue", 0.0);
    set("biome", 0.0);  // (Falcon's levels are not divided into biomes the game publishes ids for)
    set("renderStage", 0.0);
    set("lightningBoltPosition.w", 0.0);

    // The sun, moon and up vectors in view space, as the uniform values are.
    const float* view = frame.view.m.data();
    const auto toView = [view](float x, float y, float z) {
        return std::array<double, 3>{view[0] * x + view[4] * y + view[8] * z, view[1] * x + view[5] * y + view[9] * z,
                                     view[2] * x + view[6] * y + view[10] * z};
    };
    const double cosine = std::cos(static_cast<double>(frame.sunAngle));
    const double sine = std::sin(static_cast<double>(frame.sunAngle));
    const auto sun = toView(static_cast<float>(cosine), static_cast<float>(sine), 0.0f);
    const bool day = sine >= 0.0;
    const auto up = toView(0.0f, 1.0f, 0.0f);
    const char* const xyz[] = {"x", "y", "z"};
    for (int c = 0; c < 3; ++c) {
        set(std::string("sunPosition.") + xyz[c], sun[static_cast<std::size_t>(c)]);
        set(std::string("moonPosition.") + xyz[c], -sun[static_cast<std::size_t>(c)]);
        set(std::string("shadowLightPosition.") + xyz[c], day ? sun[static_cast<std::size_t>(c)] : -sun[static_cast<std::size_t>(c)]);
        set(std::string("upPosition.") + xyz[c], up[static_cast<std::size_t>(c)]);
    }
    const auto setMatrix = [&set](const char* name, const Matrix4f& matrix) {
        for (int column = 0; column < 4; ++column) {
            for (int row = 0; row < 4; ++row) {
                set(std::string(name) + "." + std::to_string(column) + "." + std::to_string(row),
                    matrix.m[static_cast<std::size_t>(column * 4 + row)]);
            }
        }
    };
    setMatrix("gbufferModelView", frame.view);
    setMatrix("gbufferModelViewInverse", frame.viewInverse);
    setMatrix("gbufferProjection", frame.projection);
    setMatrix("gbufferProjectionInverse", frame.projectionInverse);
    setMatrix("gbufferPreviousModelView", frame.view);
    setMatrix("gbufferPreviousProjection", frame.projection);

    std::vector<std::array<double, 4>> out(values.size());
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (values[i].components > 1 && !values[i].componentExpressions.empty()) {
            for (std::size_t c = 0; c < values[i].componentExpressions.size() && c < 4; ++c) {
                Parser parser{values[i].componentExpressions[c], variables};
                out[i][c] = parser.expression();
            }
        } else {
            Parser parser{values[i].expression, variables};
            out[i][0] = parser.expression();
        }
        if (!values[i].name.empty()) {
            variables.named[values[i].name] = out[i][0];
            if (values[i].components > 1) {
                const char* const fields[] = {"x", "y", "z", "w"};
                for (int c = 0; c < values[i].components && c < 4; ++c) {
                    variables.named[values[i].name + "." + fields[c]] = out[i][static_cast<std::size_t>(c)];
                }
            }
        }
    }
    return out;
}

// Splits "vec3(a, b, c)" into its top-level arguments (nullopt for anything else).
bool splitVectorConstructor(const std::string& expression, int components, std::vector<std::string>& out) {
    auto trimLocal = [](const std::string& text) {
        const std::size_t first = text.find_first_not_of(" \t\r\n");
        if (first == std::string::npos) return std::string();
        const std::size_t last = text.find_last_not_of(" \t\r\n");
        return text.substr(first, last - first + 1);
    };
    const std::string expr = trimLocal(expression);
    const std::string prefix = "vec" + std::to_string(components) + "(";
    if (expr.rfind(prefix, 0) != 0 || expr.back() != ')') return false;
    // (the closing parenthesis must be the one matching the opening one)
    int depth = 0;
    std::size_t closing = std::string::npos;
    for (std::size_t i = prefix.size() - 1; i < expr.size(); ++i) {
        if (expr[i] == '(') ++depth;
        else if (expr[i] == ')') {
            --depth;
            if (depth == 0) {
                closing = i;
                break;
            }
        }
    }
    if (closing != expr.size() - 1) return false;
    out.clear();
    std::size_t start = prefix.size();
    depth = 0;
    for (std::size_t i = prefix.size(); i < closing; ++i) {
        if (expr[i] == '(') ++depth;
        else if (expr[i] == ')') --depth;
        else if (expr[i] == ',' && depth == 0) {
            out.push_back(trimLocal(expr.substr(start, i - start)));
            start = i + 1;
        }
    }
    out.push_back(trimLocal(expr.substr(start, closing - start)));
    if (static_cast<int>(out.size()) != components) {
        out.clear();
        return false;
    }
    return true;
}

std::vector<IrisComputedValue> readIrisComputedValues(const ShaderPacks& packs, const ShaderPackInfo& pack) {
    std::vector<IrisComputedValue> out;
    const auto file = packs.readShaderFile(pack, "shaders/shaders.properties");
    if (!file) return out;

    // The file's lines, with a trailing \ joining one to the next (BSL writes its biome values so).
    std::vector<std::string> lines;
    {
        std::string joined;
        std::size_t pos = 0;
        while (pos <= file->size()) {
            const std::size_t newline = file->find('\n', pos);
            std::string line = file->substr(pos, newline == std::string::npos ? std::string::npos : newline - pos);
            pos = newline == std::string::npos ? file->size() + 1 : newline + 1;
            std::string trimmed = trim(line);
            if (!trimmed.empty() && trimmed.back() == '\\') {
                joined += trimmed.substr(0, trimmed.size() - 1);
                continue;
            }
            lines.push_back(joined + line);
            joined.clear();
        }
        if (!joined.empty()) lines.push_back(joined);
    }

    Variables variables = baseVariables();
    struct Block {
        bool parent = true;
        bool taken = false;
        bool active = true;
    };
    std::vector<Block> blocks;

    for (const std::string& raw : lines) {
        const std::string line = trim(raw);
        const bool active = blocks.empty() || blocks.back().active;
        if (line.rfind("#if", 0) == 0) {
            const bool isIfdef = line.rfind("#ifdef", 0) == 0;
            const bool isIfndef = line.rfind("#ifndef", 0) == 0;
            const std::string rest = trim(line.substr(isIfdef ? 6 : isIfndef ? 7 : 3));
            bool condition = false;
            if (isIfdef || isIfndef) {
                condition = variables.named.find(rest) != variables.named.end();
                if (isIfndef) condition = !condition;
            } else if (!rest.empty()) {
                Parser parser{rest, variables};
                condition = parser.expression() != 0.0;
            }
            blocks.push_back(Block{active, condition, active && condition});
            continue;
        }
        if (line.rfind("#else", 0) == 0) {
            if (!blocks.empty()) {
                Block& block = blocks.back();
                block.active = block.parent && !block.taken;
                block.taken = true;
            }
            continue;
        }
        if (line.rfind("#endif", 0) == 0) {
            if (!blocks.empty()) blocks.pop_back();
            continue;
        }
        if (!active) continue;
        if (line.rfind("#define", 0) == 0) {
            const std::string rest = trim(line.substr(7));
            const std::size_t space = rest.find_first_of(" \t");
            if (space == std::string::npos) {
                variables.named[rest] = 1.0;
            } else {
                Parser parser{trim(rest.substr(space)), variables};
                variables.named[rest.substr(0, space)] = parser.expression();
            }
            continue;
        }
        if (line.empty() || line[0] == '#') continue;

        const bool isUniform = line.rfind("uniform.", 0) == 0;
        const bool isVariable = line.rfind("variable.", 0) == 0;
        if (!isUniform && !isVariable) continue;
        const std::size_t afterPrefix = isUniform ? 8 : 9;  // (just past "uniform." / "variable.")
        const std::size_t dot = line.find('.', afterPrefix);
        const std::size_t equals = line.find('=');
        if (dot == std::string::npos || equals == std::string::npos || dot > equals) continue;
        const std::string type = trim(line.substr(afterPrefix, dot - afterPrefix));
        const std::string name = trim(line.substr(dot + 1, equals - dot - 1));
        const std::string expression = trim(line.substr(equals + 1));
        if (name.empty() || expression.empty()) continue;
        IrisComputedValue::Type kind = IrisComputedValue::Type::Float;
        int components = 1;
        if (type == "float") kind = IrisComputedValue::Type::Float;
        else if (type == "int") kind = IrisComputedValue::Type::Int;
        else if (type == "bool") kind = IrisComputedValue::Type::Bool;
        else if (type == "vec2") components = 2;
        else if (type == "vec3") components = 3;
        else if (type == "vec4") components = 4;
        else continue;  // (a type this build does not know)
        IrisComputedValue value;
        value.name = name;
        value.variable = isVariable;
        value.type = kind;
        value.expression = expression;
        if (components > 1) {
            if (!splitVectorConstructor(expression, components, value.componentExpressions)) continue;
            value.components = components;
        }
        out.push_back(std::move(value));
    }
    return out;
}

}  // namespace falcon