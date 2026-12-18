#pragma once

// One self-contained HTML page that shows a model's parts in 3D, to scale, for a person to turn,
// measure and inspect in any browser without OpenSCAD.

#include <cstddef>
#include <memory>
#include <ostream>
#include <string>
#include <vector>

#include "core/ModifierOverlays.h"
#include "geometry/InterferenceCheck.h"

class Camera;
class Geometry;
class GeometryEvaluator;
class Tree;

namespace html {

struct Part {
  int number = 0;
  std::string status;  // "shown", "background" (drawn as a % overlay) or "empty"
  std::string name;
  std::string description;
  interference::SourceRef loc;
  std::shared_ptr<const Geometry> geometry;  // null unless shown
};

// The direct children of tree.root(), numbered from 1 as --interference-check numbers them. A root
// that places or combines its children (the ! of a transform or a difference(), say) is one part.
std::vector<Part> collectParts(const Tree& tree, GeometryEvaluator& evaluator);

struct Info {
  std::string title;  // the input file's name; the page carries no absolute paths
  std::vector<std::string> defines;
  std::string parameterSet;
  double time = 0.0;
};

struct Stats {
  int partsShown = 0;
  std::size_t triangles = 0;
};

// `overlays` are the # and % meshes overlay::collect() finds; `report`, when not null, adds where the
// parts overlap. Returns false, having said why, when there is nothing to show.
bool exportViewer(const std::vector<Part>& parts, const std::vector<overlay::Mesh>& overlays,
                  const interference::Report *report, const Tree& tree, const Camera& camera,
                  const Info& info, std::ostream& out, Stats *stats = nullptr);

}  // namespace html
