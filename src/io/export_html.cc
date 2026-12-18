#include "io/export_html.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <ostream>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "core/ModuleInstantiation.h"
#include "core/Settings.h"
#include "core/Tree.h"
#include "core/node.h"
#include "geometry/Geometry.h"
#include "geometry/GeometryEvaluator.h"
#include "geometry/PolySet.h"
#include "geometry/PolySetUtils.h"
#include "geometry/Polygon2d.h"
#include "geometry/linalg.h"
#include "geometry/manifold/ManifoldGeometry.h"
#include "glview/Camera.h"
#include "glview/ColorMap.h"
#include "io/export.h"
#include "json/json.hpp"
#include "utils/printutils.h"
#include "version.h"

// resources/viewer/viewer.html, compiled in by cmake/EmbedFile.cmake.
extern const unsigned char openscad_viewer_template[];
extern const std::size_t openscad_viewer_template_size;

namespace html {

namespace {

using json = nlohmann::ordered_json;

constexpr std::string_view kSceneMarker = "<!-- OPENSCAD_SCENE -->";
constexpr std::size_t kMaxDescription = 240;

// As the GUI draws them: Renderer::Renderer() and VBORenderer::prepareOverlays().
const Color4f kHighlightColor(255, 81, 81, 128);
const Color4f kBackgroundColor(180, 180, 180, 128);
const Color4f kOverlapColor(1.0f, 0.25f, 0.25f, 0.6f);

double rounded(double v, double scale)
{
  return std::round(v * scale) / scale;
}

json colorJson(const Color4f& c)
{
  return {rounded(c.r(), 1e4), rounded(c.g(), 1e4), rounded(c.b(), 1e4), rounded(c.a(), 1e4)};
}

json bboxJson(const BoundingBox& bbox)
{
  if (bbox.isEmpty()) return nullptr;
  return {
    {"min", {bbox.min().x(), bbox.min().y(), bbox.min().z()}},
    {"max", {bbox.max().x(), bbox.max().y(), bbox.max().z()}},
  };
}

json locationJson(const interference::SourceRef& loc)
{
  if (!loc.valid) return nullptr;
  return {
    {"file", loc.relFile},         {"line", loc.line}, {"column", loc.column}, {"end_line", loc.endLine},
    {"end_column", loc.endColumn},
  };
}

std::string shortened(std::string text)
{
  if (text.size() <= kMaxDescription) return text;
  text.resize(kMaxDescription);
  return text + "...";
}

// Typed arrays travel in script elements of their own, as little-endian base64, which keeps the
// JSON small and lets the page decode each straight into an ArrayBuffer.
class Blobs
{
public:
  template <typename T>
  int add(const std::vector<T>& values)
  {
    static_assert(sizeof(T) == 2 || sizeof(T) == 4);
    using Bits = std::conditional_t<sizeof(T) == 4, uint32_t, uint16_t>;
    std::vector<uint8_t> bytes(values.size() * sizeof(T));
    uint8_t *p = bytes.data();
    for (const T value : values) {
      Bits bits;
      std::memcpy(&bits, &value, sizeof(T));
      for (std::size_t i = 0; i < sizeof(T); ++i) *p++ = static_cast<uint8_t>(bits >> (8 * i));
    }
    blobs_.push_back(std::move(bytes));
    return static_cast<int>(blobs_.size()) - 1;
  }

  void write(std::ostream& out) const
  {
    for (std::size_t i = 0; i < blobs_.size(); ++i) {
      out << "<script type=\"application/octet-stream\" id=\"openscad-blob-" << i << "\">";
      writeBase64(out, blobs_[i]);
      out << "</script>\n";
    }
  }

private:
  static void writeBase64(std::ostream& out, const std::vector<uint8_t>& bytes)
  {
    static constexpr char kDigits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string chunk;
    chunk.reserve(8192 + 4);
    const std::size_t n = bytes.size();
    std::size_t i = 0;
    for (; i + 2 < n; i += 3) {
      const uint32_t v = (uint32_t{bytes[i]} << 16) | (uint32_t{bytes[i + 1]} << 8) | bytes[i + 2];
      chunk += kDigits[v >> 18];
      chunk += kDigits[(v >> 12) & 63];
      chunk += kDigits[(v >> 6) & 63];
      chunk += kDigits[v & 63];
      if (chunk.size() >= 8192) {
        out << chunk;
        chunk.clear();
      }
    }
    if (i + 1 == n) {
      const uint32_t v = uint32_t{bytes[i]} << 16;
      chunk += kDigits[v >> 18];
      chunk += kDigits[(v >> 12) & 63];
      chunk += "==";
    } else if (i + 2 == n) {
      const uint32_t v = (uint32_t{bytes[i]} << 16) | (uint32_t{bytes[i + 1]} << 8);
      chunk += kDigits[v >> 18];
      chunk += kDigits[(v >> 12) & 63];
      chunk += kDigits[(v >> 6) & 63];
      chunk += '=';
    }
    out << chunk;
  }

  std::vector<std::vector<uint8_t>> blobs_;
};

class Meshes
{
public:
  // Faces the polyset leaves uncolored take `fill`, and so do all of them when `force`.
  int add(const PolySet& input, const Color4f& fill, bool force)
  {
    std::unique_ptr<PolySet> tessellated;
    const PolySet *ps = &input;
    if (!input.isTriangular()) {
      tessellated = PolySetUtils::tessellate_faces(input);
      ps = tessellated.get();
    }
    if (!ps || ps->indices.empty()) return -1;

    std::vector<float> positions;
    positions.reserve(3 * ps->vertices.size());
    BoundingBox bbox;
    for (const auto& v : ps->vertices) {
      positions.push_back(static_cast<float>(v.x()));
      positions.push_back(static_cast<float>(v.y()));
      positions.push_back(static_cast<float>(v.z()));
      bbox.extend(v);
    }

    std::vector<uint32_t> indices;
    indices.reserve(3 * ps->indices.size());
    std::vector<uint16_t> triColors;
    triColors.reserve(ps->indices.size());
    std::vector<Color4f> palette;
    std::map<Color4f, uint16_t> paletteIndex;
    for (std::size_t i = 0; i < ps->indices.size(); ++i) {
      const auto& tri = ps->indices[i];
      if (tri.size() != 3) continue;
      Color4f color = fill;
      if (!force && i < ps->color_indices.size()) {
        const int32_t ci = ps->color_indices[i];
        if (ci >= 0 && ci < static_cast<int32_t>(ps->colors.size())) {
          color = ps->colors[ci].filledFrom(fill);
        }
      }
      auto it = paletteIndex.find(color);
      if (it == paletteIndex.end()) {
        if (palette.size() < 0xffff) {
          it = paletteIndex.emplace(color, static_cast<uint16_t>(palette.size())).first;
          palette.push_back(color);
        } else {
          it = paletteIndex.begin();
        }
      }
      for (const int k : tri) indices.push_back(static_cast<uint32_t>(k));
      triColors.push_back(it->second);
    }
    if (indices.empty()) return -1;

    json mesh;
    mesh["positions"] = blobs.add(positions);
    if (ps->vertices.size() <= 0x10000) {
      mesh["indices"] = blobs.add(std::vector<uint16_t>(indices.begin(), indices.end()));
      mesh["indexBits"] = 16;
    } else {
      mesh["indices"] = blobs.add(indices);
    }
    if (palette.size() > 1) mesh["triColors"] = blobs.add(triColors);
    json colors = json::array();
    for (const auto& c : palette) colors.push_back(colorJson(c));
    mesh["palette"] = std::move(colors);
    mesh["triangles"] = triColors.size();
    mesh["bbox"] = bboxJson(bbox);
    triangles += triColors.size();
    meshes.push_back(std::move(mesh));
    return static_cast<int>(meshes.size()) - 1;
  }

  json meshes = json::array();
  Blobs blobs;
  std::size_t triangles = 0;
};

std::shared_ptr<const PolySet> trianglesOf(const std::shared_ptr<const Geometry>& geom)
{
  if (auto polygon = std::dynamic_pointer_cast<const Polygon2d>(geom)) return polygon->tessellate();
  return PolySetUtils::getGeometryAsPolySet(geom);
}

bool splitsIntoParts(const AbstractNode& root)
{
  return dynamic_cast<const GroupNode *>(&root) || dynamic_cast<const ListNode *>(&root);
}

// The number collectParts() gives the part holding path.front(), where `path` runs out to `root`.
int partNumber(const std::deque<std::shared_ptr<const AbstractNode>>& path, const AbstractNode& root)
{
  if (!splitsIntoParts(root)) return path.empty() ? 0 : 1;
  if (path.size() < 2) return 0;
  const auto& children = root.getChildren();
  for (std::size_t i = 0; i < children.size(); ++i) {
    if (children[i] == path[path.size() - 2]) return static_cast<int>(i) + 1;
  }
  return 0;
}

json cameraJson(const Camera& camera)
{
  const auto vpt = camera.getVpt();
  const auto vpr = camera.getVpr();
  return {
    {"vpt", {vpt.x(), vpt.y(), vpt.z()}},
    {"vpr", {vpr.x(), vpr.y(), vpr.z()}},
    {"vpd", camera.zoomValue()},
    {"vpf", camera.fovValue()},
    {"projection",
     camera.projection == Camera::ProjectionType::ORTHOGONAL ? "orthogonal" : "perspective"},
    {"viewall", camera.viewall},
    {"autocenter", camera.autocenter},
  };
}

json overlayJson(const overlay::Mesh& mesh, int meshIndex, const Tree& tree)
{
  json o;
  o["kind"] = mesh.kind == overlay::Kind::Highlight ? "highlight" : "background";
  o["mesh"] = meshIndex;
  std::deque<std::shared_ptr<const AbstractNode>> path;
  const auto node =
    mesh.index >= 0 && tree.root() ? tree.root()->getNodeByID(mesh.index, path) : nullptr;
  o["name"] = node ? interference::pickerDisplayName(*node) : "";
  o["location"] = node ? locationJson(interference::sourceRef(*node, tree)) : nullptr;
  const int part = node ? partNumber(path, *tree.root()) : 0;
  o["part"] = part ? json(part) : json(nullptr);
  return o;
}

json collisionJson(const interference::Collision& collision, Meshes& meshes)
{
  json c;
  c["parts"] = {collision.partA, collision.partB};
  c["volume"] = rounded(collision.volume, 1e6);
  if (collision.overlap) {
    if (const auto ps = collision.overlap->toPolySet(); ps && !ps->isEmpty()) {
      if (const int m = meshes.add(*ps, kOverlapColor, true); m >= 0) c["mesh"] = m;
    }
  }
  json primitives = json::array();
  for (const auto& prim : collision.primitives) {
    json chain = json::array();
    for (const auto& step : prim.chain) chain.push_back(step.label);
    primitives.push_back({
      {"part", prim.part},
      {"name", prim.name},
      {"location", locationJson(prim.loc)},
      {"volume", rounded(prim.volume, 1e6)},
      {"chain", std::move(chain)},
    });
  }
  c["primitives"] = std::move(primitives);
  return c;
}

// The scene as JSON that can sit inside a script element: "<" only ever occurs in strings, where
// "<" reads the same.
std::string scriptSafe(const json& scene)
{
  const std::string text = scene.dump(-1, ' ', false, json::error_handler_t::replace);
  std::string safe;
  safe.reserve(text.size());
  for (const char ch : text) {
    if (ch == '<') safe += "\\u003c";
    else safe += ch;
  }
  return safe;
}

}  // namespace

std::vector<Part> collectParts(const Tree& tree, GeometryEvaluator& evaluator)
{
  std::vector<Part> parts;
  const auto& root = tree.root();
  if (!root) return parts;

  std::vector<std::shared_ptr<const AbstractNode>> nodes;
  if (splitsIntoParts(*root)) {
    nodes.assign(root->getChildren().begin(), root->getChildren().end());
  } else {
    nodes.push_back(root);
  }

  int number = 0;
  for (const auto& node : nodes) {
    Part part;
    part.number = ++number;
    part.status = "empty";
    if (!node) {
      parts.push_back(std::move(part));
      continue;
    }
    part.name = interference::pickerDisplayName(*node);
    part.description = shortened(node->toString());
    part.loc = interference::sourceRef(*node, tree);
    if (node->modinst && node->modinst->isBackground()) {
      part.status = "background";
      parts.push_back(std::move(part));
      continue;
    }
    // Translucent pieces apart, as the 3D view draws them.
    std::shared_ptr<const Geometry> geom = evaluator.evaluateDisplay(*node);
    if (!geom) geom = evaluator.evaluateGeometry(*node, true);
    if (geom && !geom->isEmpty()) {
      part.status = "shown";
      part.geometry = std::move(geom);
    }
    parts.push_back(std::move(part));
  }
  return parts;
}

bool exportViewer(const std::vector<Part>& parts, const std::vector<overlay::Mesh>& overlays,
                  const interference::Report *report, const Tree& tree, const Camera& camera,
                  const Info& info, std::ostream& out, Stats *stats)
{
  const std::string_view page(reinterpret_cast<const char *>(openscad_viewer_template),
                              openscad_viewer_template_size);
  const std::size_t marker = page.find(kSceneMarker);
  if (marker == std::string_view::npos) {
    LOG(message_group::Error, "The HTML viewer's template has no scene marker.");
    return false;
  }

  const ColorScheme& scheme = ColorMap::inst()->activeColorScheme();
  const Color4f face = ColorMap::getColor(scheme, RenderColor::CGAL_FACE_FRONT_COLOR);
  const Color4f face2d = ColorMap::getColor(scheme, RenderColor::CGAL_FACE_2D_COLOR);
  Meshes meshes;
  int partsShown = 0;

  json partsJson = json::array();
  json poseParts = json::array();
  for (const auto& part : parts) {
    json p;
    p["number"] = part.number;
    p["status"] = part.status;
    p["name"] = part.name;
    p["description"] = part.description;
    p["location"] = locationJson(part.loc);
    if (part.geometry) {
      const unsigned dim = part.geometry->getDimension();
      const auto ps = trianglesOf(part.geometry);
      const int mesh = ps ? meshes.add(*ps, dim == 2 ? face2d : face, false) : -1;
      if (mesh >= 0) {
        p["dimension"] = dim;
        p["bbox"] = bboxJson(part.geometry->getBoundingBox());
        poseParts.push_back({{"part", part.number}, {"mesh", mesh}});
        ++partsShown;
      } else {
        p["status"] = "empty";
      }
    }
    partsJson.push_back(std::move(p));
  }

  json overlaysJson = json::array();
  for (const auto& mesh : overlays) {
    if (mesh.kind == overlay::Kind::Interference || !mesh.polyset) continue;
    Color4f fill = mesh.kind == overlay::Kind::Highlight ? kHighlightColor : kBackgroundColor;
    if (mesh.ownColors) fill = mesh.polyset->getDimension() == 2 ? face2d : face;
    const int m = meshes.add(*mesh.polyset, fill, !mesh.ownColors);
    if (m >= 0) overlaysJson.push_back(overlayJson(mesh, m, tree));
  }

  json collisionsJson = json::array();
  if (report) {
    for (const auto& collision : report->collisions) {
      collisionsJson.push_back(collisionJson(collision, meshes));
    }
  }

  if (partsShown == 0 && overlaysJson.empty()) {
    LOG("Current top level object is empty.");
    return false;
  }

  json scene;
  scene["schema"] = 1;
  scene["info"] = {
    {"title", info.title},
    {"generator", {{"name", "OpenSCAD"}, {"version", openscad_versionnumber}}},
    {"created", get_current_iso8601_date_time_utc()},
    {"units", "mm"},
    {"defines", info.defines},
    {"parameterSet", info.parameterSet},
    {"t", info.time},
    {"interferenceChecked", report != nullptr},
  };
  scene["colors"] = {
    {"background", colorJson(ColorMap::getColor(scheme, RenderColor::BACKGROUND_COLOR))},
    {"backgroundStop", colorJson(ColorMap::getColor(scheme, RenderColor::BACKGROUND_STOP_COLOR))},
    {"axes", colorJson(ColorMap::getColor(scheme, RenderColor::AXES_COLOR))},
    {"edgeBrightness", scheme.edge_brightness},
  };
  scene["creaseAngle"] = Settings::Settings::edgeCreaseAngle.value();
  scene["camera"] = cameraJson(camera);
  scene["parts"] = std::move(partsJson);
  scene["meshes"] = std::move(meshes.meshes);
  scene["poses"] = json::array({{
    {"label", info.time != 0.0 ? STR("$t = ", info.time) : std::string()},
    {"parts", std::move(poseParts)},
    {"overlays", std::move(overlaysJson)},
    {"collisions", std::move(collisionsJson)},
  }});

  out << page.substr(0, marker);
  out << "<script type=\"application/json\" id=\"openscad-scene\">" << scriptSafe(scene)
      << "</script>\n";
  meshes.blobs.write(out);
  out << page.substr(marker + kSceneMarker.size());

  if (stats) {
    stats->partsShown = partsShown;
    stats->triangles = meshes.triangles;
  }
  return true;
}

}  // namespace html
