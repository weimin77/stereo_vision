#include "output.hpp"
#include <fstream>
#include <sstream>
#include <map>
#include <cmath>
#include <limits>
#include <algorithm>
#include <stdexcept>
#include <cstring>
#include <cctype>
namespace stereo {
namespace {
std::string tok(std::istream& f) {
    std::string s;
    char ch;
    while (f.get(ch)) {
        if (ch == '#') {
            f.ignore(std::numeric_limits<std::streamsize>::max(), '\n');
            continue;
        }
        if (!std::isspace((unsigned char)ch)) {
            s += ch;
            break;
        }
    }
    while (f.get(ch)) {
        if (std::isspace((unsigned char)ch)) {
            if (ch == '\r' && f.peek() == '\n')
                f.get();
            break;
        }
        s += ch;
    }
    if (s.empty())
        throw std::runtime_error("bad PPM header");
    return s;
}
bool valid(float z) { return std::isfinite(z) && z > 0; }
void check_dims(int w, int h) {
    if (w < 1 || h < 1 || w > 8192 || h > 8192)
        throw std::runtime_error("invalid output dimensions");
}
void lefloat(std::ostream& f, float x) {
    static_assert(sizeof(float) == 4, "float32 required");
    uint32_t u;
    std::memcpy(&u, &x, 4);
    char b[4];
    for (int i = 0; i < 4; i++)
        b[i] = char(u >> (8 * i));
    f.write(b, 4);
}
void be32(std::ostream& f, uint32_t u) {
    char b[4];
    for (int i = 0; i < 4; i++)
        b[i] = char(u >> (24 - 8 * i));
    f.write(b, 4);
}
void push32(std::vector<uint8_t>& b, uint32_t u) {
    for (int i = 0; i < 4; i++)
        b.push_back(uint8_t(u >> (24 - 8 * i)));
}
uint32_t crc_byte(uint32_t crc, uint8_t b) {
    static const auto table = []() {
        std::array<uint32_t, 256> t{};
        for (unsigned i = 0; i < 256; i++) {
            uint32_t v = i;
            for (int k = 0; k < 8; k++)
                v = (v >> 1) ^ ((v & 1) ? 0xedb88320u : 0u);
            t[i] = v;
        }
        return t;
    }();
    return (crc >> 8) ^ table[(crc ^ b) & 255];
}
void chunk(std::ostream& f, const char* type, const std::vector<uint8_t>& data) {
    be32(f, uint32_t(data.size()));
    f.write(type, 4);
    uint32_t crc = 0xffffffffu;
    for (int i = 0; i < 4; i++)
        crc = crc_byte(crc, uint8_t(type[i]));
    if (!data.empty())
        f.write(reinterpret_cast<const char*>(data.data()), data.size());
    for (uint8_t b : data)
        crc = crc_byte(crc, b);
    be32(f, crc ^ 0xffffffffu);
}
std::array<uint8_t, 3> render(float z, double lo, double hi) {
    if (!valid(z))
        return {0, 0, 0};
    // Near red, far blue; fixed distance mapping, black only for invalid pixels.
    double t = 1 - std::max(0.0, std::min(1.0, (z - lo) / (hi - lo)));
    auto c = [&](double center) {
        return uint8_t(std::lround(255 * std::max(0.0, std::min(1.0, 1.5 - std::abs(4 * t - center)))));
    };
    return {c(3), c(2), c(1)};
}
} // namespace
RGBImage read_ppm(const std::string& p) {
    std::ifstream f(p, std::ios::binary);
    if (!f || tok(f) != "P6")
        throw std::runtime_error("expected binary RGB P6 PPM: " + p);
    RGBImage im;
    im.width = std::stoi(tok(f));
    im.height = std::stoi(tok(f));
    check_dims(im.width, im.height);
    if (tok(f) != "255")
        throw std::runtime_error("PPM maxval must be 255");
    im.pixels.resize(size_t(im.width) * im.height * 3);
    f.read(reinterpret_cast<char*>(im.pixels.data()), im.pixels.size());
    if (!f)
        throw std::runtime_error("truncated RGB image");
    return im;
}
RGBCalibration read_rgb_calibration(const std::string& path) {
    std::ifstream f(path);
    if (!f)
        throw std::runtime_error("cannot open RGB calibration: " + path);
    std::map<std::string, double> m;
    std::string s;
    while (std::getline(f, s)) {
        s = s.substr(0, s.find('#'));
        std::replace(s.begin(), s.end(), '=', ' ');
        std::istringstream in(s);
        std::string k;
        double x;
        if (!(in >> k))
            continue;
        if (!(in >> x) || !std::isfinite(x))
            throw std::runtime_error("bad RGB calibration field: " + k);
        m[k] = x;
    }
    auto get = [&](const std::string& k) {
        if (!m.count(k))
            throw std::runtime_error("missing RGB calibration: " + k);
        return m[k];
    };
    RGBCalibration c;
    double w = get("width"), h = get("height"), model = get("model");
    if (w < 1 || w > 8192 || h < 1 || h > 8192 || w != std::floor(w) || h != std::floor(h) || model < 0 || model > 2 ||
        model != std::floor(model))
        throw std::runtime_error("invalid RGB dimensions/model");
    c.width = int(w);
    c.height = int(h);
    c.model = int(model);
    c.fx = get("fx");
    c.fy = get("fy");
    c.cx = get("cx");
    c.cy = get("cy");
    if (!(c.fx > 0 && c.fy > 0))
        throw std::runtime_error("invalid RGB focal length");
    for (int i = 0; i < 5; i++)
        c.d[i] = get("d" + std::to_string(i));
    for (int i = 0; i < 9; i++)
        c.R[i] = get("r" + std::to_string(i));
    for (int i = 0; i < 3; i++)
        c.t[i] = get("t" + std::to_string(i));
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) {
            double q = 0;
            for (int k = 0; k < 3; k++)
                q += c.R[i * 3 + k] * c.R[j * 3 + k];
            if (std::abs(q - (i == j ? 1 : 0)) > 1e-3)
                throw std::runtime_error("RGB rotation not orthonormal");
        }
    double det = c.R[0] * (c.R[4] * c.R[8] - c.R[5] * c.R[7]) - c.R[1] * (c.R[3] * c.R[8] - c.R[5] * c.R[6]) +
                 c.R[2] * (c.R[3] * c.R[7] - c.R[4] * c.R[6]);
    if (std::abs(det - 1) > 1e-3)
        throw std::runtime_error("RGB rotation determinant not +1");
    return c;
}
bool project_rgb(const RGBCalibration& c, double X, double Y, double Z, double& u, double& v, double& zc) {
    double a = c.R[0] * X + c.R[1] * Y + c.R[2] * Z + c.t[0], b = c.R[3] * X + c.R[4] * Y + c.R[5] * Z + c.t[1];
    zc = c.R[6] * X + c.R[7] * Y + c.R[8] * Z + c.t[2];
    if (!(zc > 0) || !std::isfinite(zc))
        return false;
    double x = a / zc, y = b / zc;
    if (c.model) {
        double rr = x * x + y * y, rad = 1 + rr * (c.d[0] + rr * (c.d[1] + rr * c.d[4]));
        double xx = x * rad, yy = y * rad;
        // RealSense modified/inverse projection uses radially scaled tangential coordinates.
        if (c.model == 2) {
            x = xx;
            y = yy;
        }
        double xd = xx + 2 * c.d[2] * x * y + c.d[3] * (rr + 2 * x * x);
        double yd = yy + 2 * c.d[3] * x * y + c.d[2] * (rr + 2 * y * y);
        x = xd;
        y = yd;
    }
    u = c.fx * x + c.cx;
    v = c.fy * y + c.cy;
    return std::isfinite(u) && std::isfinite(v) && u >= 0 && v >= 0 && u <= c.width - 1 && v <= c.height - 1;
}
CloudStats write_cloud(const std::string& path, const Calibration& c, const std::vector<float>& depth,
                       const RGBImage* rgb, const RGBCalibration* rc, double occ) {
    check_dims(c.width, c.height);
    if (depth.size() != size_t(c.width) * c.height || !(c.fx > 0 && c.fy > 0) || !std::isfinite(c.cx_left) ||
        !std::isfinite(c.cy))
        throw std::runtime_error("cloud calibration/size mismatch");
    if (bool(rgb) != bool(rc) || !std::isfinite(occ) || occ < 0)
        throw std::runtime_error("invalid RGB mapping arguments");
    if (rgb && (rgb->width != rc->width || rgb->height != rc->height ||
                rgb->pixels.size() != size_t(rc->width) * rc->height * 3))
        throw std::runtime_error("RGB calibration/image mismatch");
    CloudStats stats;
    stats.vertices = std::count_if(depth.begin(), depth.end(), valid);
    std::ofstream f(path, std::ios::binary);
    if (!f)
        throw std::runtime_error("cannot open cloud: " + path);
    f << "ply\nformat binary_little_endian 1.0\ncomment XYZ in metres, rectified left camera frame\nelement vertex "
      << stats.vertices << "\nproperty float x\nproperty float y\nproperty float z\n";
    if (rgb)
        f << "property uchar red\nproperty uchar green\nproperty uchar blue\n";
    f << "end_header\n";
    auto xyz = [&](int x, int y, double& X, double& Y, double& Z) {
        Z = depth[size_t(y) * c.width + x] * 0.001;
        X = (x - c.cx_left) * Z / c.fx;
        Y = (y - c.cy) * Z / c.fy;
    };
    std::vector<float> zbuf;
    if (rgb && occ > 0) {
        zbuf.assign(size_t(rc->width) * rc->height, std::numeric_limits<float>::infinity());
        for (int y = 0; y < c.height; y++)
            for (int x = 0; x < c.width; x++) {
                if (!valid(depth[size_t(y) * c.width + x]))
                    continue;
                double X, Y, Z, u, v, zc;
                xyz(x, y, X, Y, Z);
                if (project_rgb(*rc, X, Y, Z, u, v, zc)) {
                    size_t j = size_t(std::lround(v)) * rc->width + std::lround(u);
                    zbuf[j] = std::min(zbuf[j], float(zc));
                }
            }
    }
    for (int y = 0; y < c.height; y++)
        for (int x = 0; x < c.width; x++) {
            if (!valid(depth[size_t(y) * c.width + x]))
                continue;
            double X, Y, Z;
            xyz(x, y, X, Y, Z);
            lefloat(f, float(X));
            lefloat(f, float(Y));
            lefloat(f, float(Z));
            if (rgb) {
                std::array<uint8_t, 3> color{128, 128, 128};
                double u, v, zc;
                if (project_rgb(*rc, X, Y, Z, u, v, zc) &&
                    (zbuf.empty() || zc <= zbuf[size_t(std::lround(v)) * rc->width + std::lround(u)] + occ * .001)) {
                    int x0 = int(u), y0 = int(v), x1 = std::min(x0 + 1, rc->width - 1),
                        y1 = std::min(y0 + 1, rc->height - 1);
                    double a = u - x0, b = v - y0;
                    for (int k = 0; k < 3; k++) {
                        auto at = [&](int xx, int yy) { return rgb->pixels[(size_t(yy) * rc->width + xx) * 3 + k]; };
                        color[k] = uint8_t(std::lround((1 - b) * ((1 - a) * at(x0, y0) + a * at(x1, y0)) +
                                                       b * ((1 - a) * at(x0, y1) + a * at(x1, y1))));
                    }
                    stats.colored++;
                }
                f.write(reinterpret_cast<const char*>(color.data()), 3);
            }
        }
    if (!f)
        throw std::runtime_error("cloud write failed: " + path);
    return stats;
}
void write_depth_render(const std::string& path, int w, int h, const std::vector<float>& depth, double lo, double hi) {
    check_dims(w, h);
    if (depth.size() != size_t(w) * h || !std::isfinite(lo) || !std::isfinite(hi) || lo < 0 || hi <= lo)
        throw std::runtime_error("bad depth render arguments");
    std::ofstream f(path, std::ios::binary);
    if (!f)
        throw std::runtime_error("cannot open PNG: " + path);
    const unsigned char sig[] = {137, 80, 78, 71, 13, 10, 26, 10};
    f.write(reinterpret_cast<const char*>(sig), 8);
    std::vector<uint8_t> b;
    push32(b, w);
    push32(b, h);
    b.insert(b.end(), {8, 2, 0, 0, 0});
    chunk(f, "IHDR", b);
    // A single zlib stream, stored DEFLATE blocks (one per scanline), no external libraries.
    uint32_t s1 = 1, s2 = 0;
    std::vector<uint8_t> line(size_t(w) * 3 + 1);
    b.reserve(line.size() + 12);
    for (int y = 0; y < h; y++) {
        line[0] = 0;
        for (int x = 0; x < w; x++) {
            auto c = render(depth[size_t(y) * w + x], lo, hi);
            std::copy(c.begin(), c.end(), line.begin() + 1 + 3 * x);
        }
        for (uint8_t v : line) {
            s1 = (s1 + v) % 65521u;
            s2 = (s2 + s1) % 65521u;
        }
        b.clear();
        if (y == 0)
            b.insert(b.end(), {0x78, 0x01});
        b.push_back(y == h - 1 ? 1 : 0);
        uint16_t n = uint16_t(line.size()), inv = uint16_t(~n);
        b.insert(b.end(), {uint8_t(n), uint8_t(n >> 8), uint8_t(inv), uint8_t(inv >> 8)});
        b.insert(b.end(), line.begin(), line.end());
        if (y == h - 1)
            push32(b, (s2 << 16) | s1);
        chunk(f, "IDAT", b);
    }
    chunk(f, "IEND", {});
    if (!f)
        throw std::runtime_error("PNG write failed: " + path);
}
} // namespace stereo
