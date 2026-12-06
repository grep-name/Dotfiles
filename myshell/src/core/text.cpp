#include <algorithm>
#include "text.hpp"

#include <fontconfig/fontconfig.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_MULTIPLE_MASTERS_H
#include <GLES3/gl3.h>
#include <harfbuzz/hb-ft.h>
#include <harfbuzz/hb.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <tuple>
#include <unordered_map>
#include <vector>

#include "gfx.hpp"

namespace {

FT_Library gFt = nullptr;

struct Face {
    FT_Face ft = nullptr;
    hb_font_t* hb = nullptr;
    std::vector<FT_ULong> axisTags;
    std::vector<FT_Fixed> axisMin, axisMax, axisDef;
    // last applied state, to avoid redundant FreeType calls
    float appliedPx = -1, appliedW = -1, appliedFill = -1, appliedRound = -1;
};

std::string matchFile(const char* family) {
    FcPattern* pat = FcNameParse(reinterpret_cast<const FcChar8*>(family));
    FcConfigSubstitute(nullptr, pat, FcMatchPattern);
    FcDefaultSubstitute(pat);
    FcResult res;
    FcPattern* m = FcFontMatch(nullptr, pat, &res);
    std::string out;
    FcChar8* file = nullptr;
    if (m && FcPatternGetString(m, FC_FILE, 0, &file) == FcResultMatch) out = reinterpret_cast<char*>(file);
    if (m) FcPatternDestroy(m);
    FcPatternDestroy(pat);
    return out;
}

Face* openFace(const std::string& path) {
    auto* f = new Face;
    if (path.empty() || FT_New_Face(gFt, path.c_str(), 0, &f->ft)) {
        delete f;
        return nullptr;
    }
    FT_MM_Var* mm = nullptr;
    if ((f->ft->face_flags & FT_FACE_FLAG_MULTIPLE_MASTERS) && FT_Get_MM_Var(f->ft, &mm) == 0) {
        for (FT_UInt i = 0; i < mm->num_axis; ++i) {
            f->axisTags.push_back(mm->axis[i].tag);
            f->axisMin.push_back(mm->axis[i].minimum);
            f->axisMax.push_back(mm->axis[i].maximum);
            f->axisDef.push_back(mm->axis[i].def);
        }
        FT_Done_MM_Var(gFt, mm);
    }
    f->hb = hb_ft_font_create_referenced(f->ft);
    return f;
}

Face* gFaces[3] = {};
std::unordered_map<std::string, Face*> gFallbackByFile;
std::unordered_map<uint32_t, Face*> gFallbackByChar;

constexpr FT_ULong tag(char a, char b, char c, char d) {
    return (FT_ULong(a) << 24) | (FT_ULong(b) << 16) | (FT_ULong(c) << 8) | FT_ULong(d);
}

void apply(Face* f, float px, float weight, float fill, float round, float logicalSize) {
    if (f->appliedPx == px && f->appliedW == weight && f->appliedFill == fill && f->appliedRound == round) return;
    FT_Set_Pixel_Sizes(f->ft, 0, static_cast<FT_UInt>(std::lround(px)));
    if (!f->axisTags.empty()) {
        std::vector<FT_Fixed> c(f->axisDef);
        for (size_t i = 0; i < c.size(); ++i) {
            double v;
            const FT_ULong t = f->axisTags[i];
            if (t == tag('w', 'g', 'h', 't')) v = weight;
            else if (t == tag('F', 'I', 'L', 'L')) v = fill;
            else if (t == tag('R', 'O', 'N', 'D')) v = round;
            else if (t == tag('o', 'p', 's', 'z')) v = logicalSize;
            else continue;
            const FT_Fixed fx = static_cast<FT_Fixed>(v * 65536.0);
            c[i] = std::clamp(fx, f->axisMin[i], f->axisMax[i]);
        }
        FT_Set_Var_Design_Coordinates(f->ft, static_cast<FT_UInt>(c.size()), c.data());
    }
    hb_ft_font_changed(f->hb);
    f->appliedPx = px, f->appliedW = weight, f->appliedFill = fill, f->appliedRound = round;
}

Face* fallbackFor(uint32_t cp) {
    if (auto it = gFallbackByChar.find(cp); it != gFallbackByChar.end()) return it->second;
    Face* face = nullptr;
    FcPattern* pat = FcNameParse(reinterpret_cast<const FcChar8*>("sans-serif"));
    FcCharSet* cs = FcCharSetCreate();
    FcCharSetAddChar(cs, cp);
    FcPatternAddCharSet(pat, FC_CHARSET, cs);
    FcConfigSubstitute(nullptr, pat, FcMatchPattern);
    FcDefaultSubstitute(pat);
    FcResult res;
    FcPattern* m = FcFontMatch(nullptr, pat, &res);
    FcChar8* file = nullptr;
    if (m && FcPatternGetString(m, FC_FILE, 0, &file) == FcResultMatch) {
        std::string path = reinterpret_cast<char*>(file);
        auto& slot = gFallbackByFile[path];
        if (!slot) slot = openFace(path);
        if (slot && FT_Get_Char_Index(slot->ft, cp)) face = slot;
    }
    if (m) FcPatternDestroy(m);
    FcCharSetDestroy(cs);
    FcPatternDestroy(pat);
    gFallbackByChar[cp] = face;
    return face;
}

// ---- glyph atlas ----
constexpr int kAtlas = 2048;
GLuint gAtlas = 0;
int gShelfX = 0, gShelfY = 0, gShelfH = 0;

struct GlyphKey {
    Face* face; unsigned glyph; int px; int weight; int fill; int round;
    bool operator<(const GlyphKey& o) const {
        return std::tie(face, glyph, px, weight, fill, round) < std::tie(o.face, o.glyph, o.px, o.weight, o.fill, o.round);
    }
};
struct GlyphEntry { float u0, v0, u1, v1; int w, h, left, top; bool empty; };
std::map<GlyphKey, GlyphEntry> gGlyphs;

void resetAtlas() {
    if (!gAtlas) glGenTextures(1, &gAtlas);
    glBindTexture(GL_TEXTURE_2D, gAtlas);
    std::vector<unsigned char> zero(kAtlas * kAtlas, 0);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, kAtlas, kAtlas, 0, GL_RED, GL_UNSIGNED_BYTE, zero.data());
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    gShelfX = gShelfY = gShelfH = 0;
    gGlyphs.clear();
}

const GlyphEntry& glyphFor(Face* f, unsigned gid, float px, const TextStyle& st) {
    const GlyphKey key{f, gid, int(std::lround(px)), int(st.weight), int(st.fill * 100), int(st.round)};
    if (auto it = gGlyphs.find(key); it != gGlyphs.end()) return it->second;
    apply(f, px, st.weight, st.fill, st.round, st.size);
    GlyphEntry e{};
    if (FT_Load_Glyph(f->ft, gid, FT_LOAD_DEFAULT | FT_LOAD_TARGET_LIGHT) || FT_Render_Glyph(f->ft->glyph, FT_RENDER_MODE_NORMAL)) {
        e.empty = true;
        return gGlyphs[key] = e;
    }
    const FT_Bitmap& bm = f->ft->glyph->bitmap;
    e.w = bm.width, e.h = bm.rows, e.left = f->ft->glyph->bitmap_left, e.top = f->ft->glyph->bitmap_top;
    e.empty = bm.width == 0 || bm.rows == 0;
    if (!e.empty) {
        if (gShelfX + e.w + 1 > kAtlas) { gShelfX = 0; gShelfY += gShelfH + 1; gShelfH = 0; }
        if (gShelfY + e.h + 1 > kAtlas) { // atlas full: start over
            resetAtlas();
            return glyphFor(f, gid, px, st);
        }
        glBindTexture(GL_TEXTURE_2D, gAtlas);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        std::vector<unsigned char> buf(size_t(e.w) * e.h);
        for (int r = 0; r < e.h; ++r) std::memcpy(&buf[size_t(r) * e.w], bm.buffer + r * bm.pitch, e.w);
        glTexSubImage2D(GL_TEXTURE_2D, 0, gShelfX, gShelfY, e.w, e.h, GL_RED, GL_UNSIGNED_BYTE, buf.data());
        e.u0 = float(gShelfX) / kAtlas, e.v0 = float(gShelfY) / kAtlas;
        e.u1 = float(gShelfX + e.w) / kAtlas, e.v1 = float(gShelfY + e.h) / kAtlas;
        gShelfX += e.w + 1;
        gShelfH = std::max(gShelfH, e.h);
    }
    return gGlyphs[key] = e;
}

// ---- shaping ----
struct Placed { Face* face; unsigned gid; float x, y; }; // device px, relative to the pen start/baseline

uint32_t nextCodepoint(std::string_view s, size_t& i) {
    const unsigned char c = s[i];
    int len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : 4;
    uint32_t cp = len == 1 ? c : c & (0x3f >> (len - 1));
    for (int k = 1; k < len && i + k < s.size(); ++k) cp = (cp << 6) | (s[i + k] & 0x3f);
    i += len;
    return cp;
}

float shapeUncached(std::string_view s, const TextStyle& st, float scale, std::vector<Placed>* out);

// Shaping with HarfBuzz (and switching variable-font axes) is the costly part
// of text, and the same strings are drawn every frame, so results are cached.
struct ShapeKey {
    std::string s;
    int font, px, weight, fill, round, tracking;
    bool operator==(const ShapeKey&) const = default;
};
struct ShapeKeyHash {
    size_t operator()(const ShapeKey& k) const {
        size_t h = std::hash<std::string>{}(k.s);
        for (int v : {k.font, k.px, k.weight, k.fill, k.round, k.tracking}) h = h * 1000003u ^ size_t(v);
        return h;
    }
};
struct Shaped { std::vector<Placed> glyphs; float advance; };
std::unordered_map<ShapeKey, Shaped, ShapeKeyHash> gShapeCache;

const Shaped& shapeCached(std::string_view s, const TextStyle& st, float scale) {
    ShapeKey k{std::string(s), int(st.font), int(std::lround(st.size * scale * 4)), int(st.weight), int(st.fill * 100),
               int(st.round), int(std::lround(st.tracking * scale * 4))};
    if (auto it = gShapeCache.find(k); it != gShapeCache.end()) return it->second;
    if (gShapeCache.size() > 4000) gShapeCache.clear();
    Shaped r;
    r.advance = shapeUncached(s, st, scale, &r.glyphs);
    return gShapeCache.emplace(std::move(k), std::move(r)).first->second;
}

float shape(std::string_view s, const TextStyle& st, float scale, std::vector<Placed>* out) {
    const Shaped& r = shapeCached(s, st, scale);
    if (out) out->insert(out->end(), r.glyphs.begin(), r.glyphs.end());
    return r.advance;
}

// Font metrics, cached per style.
struct Metrics { float ascent, descent, cap; };
std::unordered_map<ShapeKey, Metrics, ShapeKeyHash> gMetrics;
const Metrics& metrics(const TextStyle& st, float px) {
    ShapeKey k{"", int(st.font), int(std::lround(px * 4)), int(st.weight), int(st.fill * 100), int(st.round), 0};
    if (auto it = gMetrics.find(k); it != gMetrics.end()) return it->second;
    Face* f = gFaces[int(st.font)];
    Metrics m{px, 0, px * 0.7f};
    if (f) {
        apply(f, px, st.weight, st.fill, st.round, st.size);
        m.ascent = f->ft->size->metrics.ascender / 64.0f;
        m.descent = -f->ft->size->metrics.descender / 64.0f;
        const FT_UInt g = FT_Get_Char_Index(f->ft, '0');
        if (g && !FT_Load_Glyph(f->ft, g, FT_LOAD_NO_BITMAP)) m.cap = f->ft->glyph->metrics.height / 64.0f;
    }
    return gMetrics[k] = m;
}

float shapeUncached(std::string_view s, const TextStyle& st, float scale, std::vector<Placed>* out) {
    Face* primary = gFaces[int(st.font)];
    if (!primary || s.empty()) return 0;
    const float px = st.size * scale;
    float pen = 0;
    // split into runs by which face can draw each character
    size_t i = 0;
    while (i < s.size()) {
        const size_t start = i;
        uint32_t cp = nextCodepoint(s, i);
        Face* face = (st.font == Font::Icons || FT_Get_Char_Index(primary->ft, cp) || cp < 0x20) ? primary : fallbackFor(cp);
        if (!face) face = primary;
        while (i < s.size() && st.font != Font::Icons) {
            size_t j = i;
            uint32_t c2 = nextCodepoint(s, j);
            Face* f2 = (FT_Get_Char_Index(primary->ft, c2) || c2 < 0x20) ? primary : fallbackFor(c2);
            if (!f2) f2 = primary;
            if (f2 != face) break;
            i = j;
        }
        if (st.font == Font::Icons) i = s.size();
        apply(face, px, st.weight, st.fill, st.round, st.size);
        hb_buffer_t* buf = hb_buffer_create();
        hb_buffer_add_utf8(buf, s.data() + start, int(i - start), 0, int(i - start));
        hb_buffer_guess_segment_properties(buf);
        // Proportional figures for the rounded (clock) font, so "11" doesn't gape.
        static const hb_feature_t pnum{HB_TAG('p', 'n', 'u', 'm'), 1, 0, ~0u};
        hb_shape(face->hb, buf, st.font == Font::Rounded ? &pnum : nullptr, st.font == Font::Rounded ? 1 : 0);
        unsigned n = 0;
        auto* info = hb_buffer_get_glyph_infos(buf, &n);
        auto* pos = hb_buffer_get_glyph_positions(buf, &n);
        for (unsigned k = 0; k < n; ++k) {
            if (out) out->push_back({face, info[k].codepoint, pen + pos[k].x_offset / 64.0f, -pos[k].y_offset / 64.0f});
            pen += pos[k].x_advance / 64.0f + st.tracking * scale;
        }
        hb_buffer_destroy(buf);
    }
    return pen - (s.empty() ? 0 : st.tracking * scale);
}

std::vector<Placed> gScratch;

} // namespace

namespace text {

bool init() {
    if (FT_Init_FreeType(&gFt)) return false;
    FcInit();
    gFaces[0] = openFace(matchFile("Google Sans Flex"));
    gFaces[1] = openFace(matchFile("Nunito"));
    gFaces[2] = openFace(matchFile("Material Symbols Rounded"));
    if (!gFaces[1]) gFaces[1] = gFaces[0];
    resetAtlas();
    return gFaces[0] && gFaces[2];
}

float width(std::string_view s, const TextStyle& st) { return shape(s, st, 1, nullptr); }

float ascent(const TextStyle& st) { return metrics(st, st.size).ascent; }

float capHeight(const TextStyle& st) { return metrics(st, st.size).cap; }

float drawBaseline(Painter& p, std::string_view s, float x, float y, const TextStyle& st) {
    const float scale = p.scale();
    gScratch.clear();
    const float adv = shape(s, st, scale, &gScratch);
    const float px = st.size * scale;
    // snap the baseline to device pixels for crisp text
    const float bx = std::round(x * scale), by = std::round(y * scale);
    for (auto& g : gScratch) {
        const auto& e = glyphFor(g.face, g.gid, px, st);
        if (e.empty) continue;
        const float gx = std::round(bx + g.x) + e.left, gy = by + g.y - e.top;
        p.glyph(gAtlas, gx / scale, gy / scale, e.w / scale, e.h / scale, e.u0, e.v0, e.u1, e.v1, st.color);
    }
    return adv / scale;
}

float draw(Painter& p, std::string_view s, float x, float y, const TextStyle& st) {
    return drawBaseline(p, s, x, y + ascent(st), st);
}

std::string elide(std::string_view s, const TextStyle& st, float maxWidth) {
    if (width(s, st) <= maxWidth) return std::string(s);
    std::string cut(s);
    while (!cut.empty()) {
        do cut.pop_back(); while (!cut.empty() && (static_cast<unsigned char>(cut.back()) & 0xC0) == 0x80);
        if (!cut.empty() && (static_cast<unsigned char>(cut.back()) & 0xC0) == 0xC0) cut.pop_back();
        if (width(cut + "…", st) <= maxWidth) return cut + "…";
    }
    return "…";
}

void icon(Painter& p, std::string_view name, float cx, float cy, float size, Color c, float fill, float weight) {
    TextStyle st{Font::Icons, size, weight, c, 0, fill, 0};
    // Material Symbols glyphs sit on a square em box: centre on it.
    const float w = width(name, st);
    const Metrics& m = metrics(st, size * p.scale());
    const float asc = m.ascent / p.scale(), desc = m.descent / p.scale();
    drawBaseline(p, name, cx - w / 2, cy + (asc - desc) / 2, st);
}

} // namespace text
