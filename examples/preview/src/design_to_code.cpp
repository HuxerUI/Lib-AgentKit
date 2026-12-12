#include "design_to_code.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <set>
#include <sstream>

namespace agentkit_preview {
namespace {

std::string EscapeCppString(std::string_view text) {
  std::string out;
  out.reserve(text.size() + 8);
  for (char ch : text) {
    switch (ch) {
    case '\\': out += "\\\\"; break;
    case '"': out += "\\\""; break;
    case '\n': out += "\\n"; break;
    case '\r': break;
    case '\t': out += "\\t"; break;
    default: out.push_back(ch); break;
    }
  }
  return out;
}

std::string SafeCppIdentifier(std::string_view raw, std::string_view prefix) {
  std::string out;
  for (unsigned char ch : raw) {
    if (std::isalnum(ch)) out.push_back(static_cast<char>(std::tolower(ch)));
    else if (!out.empty() && out.back() != '_') out.push_back('_');
  }
  while (!out.empty() && out.back() == '_') out.pop_back();
  if (out.empty() || std::isdigit(static_cast<unsigned char>(out.front()))) {
    out = std::string(prefix) + (out.empty() ? "" : "_" + out);
  }
  return out;
}

std::string SlugFromTitle(std::string_view title) {
  std::string out;
  bool prev_sep = false;
  for (unsigned char ch : title) {
    if (std::isalnum(ch)) {
      out.push_back(static_cast<char>(std::tolower(ch)));
      prev_sep = false;
    } else if (!out.empty() && !prev_sep) {
      out.push_back('_');
      prev_sep = true;
    }
    if (out.size() >= 32) break;
  }
  while (!out.empty() && out.back() == '_') out.pop_back();
  return out.empty() ? "design_screen" : out;
}

std::vector<const DesignNode*> RootNodes(const DesignBoard& board,
    std::map<std::string_view, const DesignNode*>& by_id) {
  std::set<std::string_view> referenced;
  for (const auto& node : board.nodes) {
    by_id.emplace(node.id, &node);
    for (const auto& child : node.children) referenced.insert(child);
  }
  std::vector<const DesignNode*> roots;
  for (const auto& node : board.nodes) {
    if (!referenced.contains(node.id)) roots.push_back(&node);
  }
  if (roots.empty() && !board.nodes.empty()) roots.push_back(&board.nodes.front());
  return roots;
}

std::string Indent(int depth) {
  return std::string(static_cast<std::size_t>(std::max(0, depth) * 2), ' ');
}

void EmitStateDecls(const DesignBoard& board, std::ostringstream& out,
    std::map<std::string_view, std::string>& state_vars) {
  std::set<std::string> used;
  auto alloc = [&](std::string_view id, std::string_view prefix) {
    auto base = SafeCppIdentifier(id, prefix);
    std::string candidate = base;
    int suffix = 2;
    while (used.contains(candidate)) candidate = base + "_" + std::to_string(suffix++);
    used.insert(candidate);
    state_vars.emplace(id, candidate);
    return candidate;
  };
  for (const auto& node : board.nodes) {
    if (node.kind == "TextField") {
      const auto var = alloc(node.id, "field");
      out << "  const auto " << var << " = UseState(TextEditingValue{});\n";
    } else if (node.kind == "CheckBox") {
      const auto var = alloc(node.id, "checked");
      out << "  const auto " << var << " = UseState(" << (node.variant == "checked" ? "true" : "false") << ");\n";
    } else if (node.kind == "Tabs" || node.kind == "ChoicePicker") {
      const auto var = alloc(node.id, "selected");
      out << "  const auto " << var << " = UseState(std::size_t{0});\n";
    } else if (node.kind == "Slider") {
      const auto var = alloc(node.id, "value");
      out << "  const auto " << var << " = UseState(50.0F);\n";
    }
  }
}

void EmitNodeExpr(const DesignNode& node, const std::map<std::string_view, const DesignNode*>& by_id,
    const std::map<std::string_view, std::string>& state_vars, std::set<std::string_view>& visited,
    int depth, std::ostringstream& out) {
  const auto pad = Indent(depth);
  if (!visited.insert(node.id).second) {
    out << pad << "Spacer()";
    return;
  }

  auto emit_children = [&](int child_depth) {
    bool first = true;
    for (const auto& cid : node.children) {
      const auto it = by_id.find(cid);
      if (it == by_id.end()) continue;
      if (!first) out << ",\n";
      EmitNodeExpr(*it->second, by_id, state_vars, visited, child_depth, out);
      first = false;
    }
    if (!first) out << "\n";
  };

  if (node.kind == "Stack" || node.kind == "Modal") {
    const bool horizontal = node.variant == "row" || node.variant == "between";
    out << pad << (horizontal ? "Row{\n" : "Column{\n");
    emit_children(depth + 1);
    out << pad << "}.With(Spacing(" << (node.variant == "dense" ? "6.0F" : "12.0F") << ")";
    if (node.variant == "card" || node.variant == "panel" || node.variant == "glass" || node.kind == "Modal") {
      out << ", Padding(16.0F), CornerRadius(12.0F), Border{colors.outline}, Background(colors.surface_container_low)";
    } else if (node.variant == "hero" || node.variant == "accent") {
      out << ", Padding(20.0F), CornerRadius(14.0F), Background(colors.primary_container)";
    }
    if (!horizontal) out << ", CrossAlign(CrossAxisAlignment::Stretch)";
    else out << ", CrossAlign(CrossAxisAlignment::Center)";
    out << ")";
  } else if (node.kind == "Split") {
    out << pad << "Row{\n";
    emit_children(depth + 1);
    out << pad << "}.With(Spacing(16.0F), CrossAlign(CrossAxisAlignment::Start))";
  } else if (node.kind == "Tabs") {
    const auto var = state_vars.at(node.id);
    out << pad << "Column{\n";
    out << Indent(depth + 1) << "Row{ /* Tabs: ";
    for (std::size_t i = 0; i < node.options.size(); ++i) {
      if (i > 0) out << ", ";
      out << EscapeCppString(node.options[i]);
    }
    out << " (active index state: " << var << ") */";
    if (!node.options.empty()) {
      out << "\n";
      for (std::size_t i = 0; i < node.options.size(); ++i) {
        out << Indent(depth + 2) << "Button(\"" << EscapeCppString(node.options[i])
            << "\").OnClick([" << var << "] { " << var << " = " << i << "U; })";
        if (i + 1 < node.options.size()) out << ",";
        out << "\n";
      }
      out << Indent(depth + 1);
    }
    out << "}.With(Spacing(8.0F))";
    if (!node.children.empty()) {
      out << ",\n";
      emit_children(depth + 1);
    } else {
      out << "\n";
    }
    out << pad << "}.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch))";
  } else if (node.kind == "Text") {
    const bool is_title = node.variant == "display" || node.variant == "heading" || node.variant == "metric";
    const bool is_label = node.variant == "caption" || node.variant == "eyebrow";
    out << pad << "Text(\"" << EscapeCppString(node.label) << "\"";
    if (is_title) out << ", TextRole::Title";
    else if (is_label) out << ", TextRole::Label";
    out << ")";
  } else if (node.kind == "Badge") {
    out << pad << "Row{Text(\"" << EscapeCppString(node.label)
        << "\", TextRole::Label)}.With(Padding(EdgeInsets::Symmetric(8.0F, 4.0F)), CornerRadius(10.0F), "
           "Background(colors.secondary_container))";
  } else if (node.kind == "Divider") {
    out << pad << "Divider()";
  } else if (node.kind == "TextField") {
    const auto var = state_vars.at(node.id);
    out << pad << "TextField(" << var << ").Label(\"" << EscapeCppString(node.label) << "\")";
    if (!node.placeholder.empty()) {
      out << ".Placeholder(\"" << EscapeCppString(node.placeholder) << "\")";
    }
    out << ".Variant(TextFieldVariant::Outlined)";
    if (node.variant == "multiline") out << ".LineLimits(TextFieldLineLimits::MultiLine(3, 6))";
    out << ".OnChanged([" << var << "](const TextEditingValue& v) { " << var << " = v; })";
  } else if (node.kind == "CheckBox") {
    const auto var = state_vars.at(node.id);
    out << pad << "Checkbox(" << var << ".Get(), \"" << EscapeCppString(node.label)
        << "\").OnChanged([" << var << "](bool v) { " << var << " = v; })";
  } else if (node.kind == "ChoicePicker") {
    const auto var = state_vars.at(node.id);
    out << pad << "Flow{\n";
    for (std::size_t i = 0; i < node.options.size(); ++i) {
      out << Indent(depth + 1) << "Button(\"" << EscapeCppString(node.options[i])
          << "\").OnClick([" << var << "] { " << var << " = " << i << "U; })";
      if (i + 1 < node.options.size()) out << ",";
      out << "\n";
    }
    out << pad << "}.With(Spacing(8.0F))";
  } else if (node.kind == "Slider") {
    out << pad << "Text(\"" << EscapeCppString(node.label) << "\", TextRole::Label)";
  } else if (node.kind == "Button") {
    out << pad << "Button(\"" << EscapeCppString(node.label) << "\").OnClick([] { /* TODO: handle "
        << SafeCppIdentifier(node.id, "action") << " */ })";
  } else if (node.kind == "Image" || node.kind == "Icon") {
    out << pad << "Column{Text(\"" << EscapeCppString(node.label.empty() ? node.kind : node.label)
        << "\", TextRole::Label)}.With(Frame{.min_height = 120.0F}, CornerRadius(10.0F), "
           "Background(colors.surface_container_high), Padding(12.0F))";
  } else {
    out << pad << "Text(\"" << EscapeCppString(node.label.empty() ? node.id : node.label) << "\")";
  }
}

void EmitNodeSpecTree(const DesignNode& node, const std::map<std::string_view, const DesignNode*>& by_id,
    std::set<std::string_view>& visited, int depth, std::ostringstream& out) {
  if (!visited.insert(node.id).second) return;
  out << Indent(depth) << "- [" << node.kind;
  if (!node.variant.empty()) out << ":" << node.variant;
  out << "] id=" << node.id;
  if (!node.label.empty()) out << " label=\"" << node.label << "\"";
  if (!node.placeholder.empty()) out << " placeholder=\"" << node.placeholder << "\"";
  if (!node.icon.empty()) out << " icon=\"" << node.icon << "\"";
  if (!node.options.empty()) {
    out << " options=[";
    for (std::size_t i = 0; i < node.options.size(); ++i) {
      if (i > 0) out << ", ";
      out << "\"" << node.options[i] << "\"";
    }
    out << "]";
  }
  if (!node.note.empty()) out << " // " << node.note;
  out << "\n";
  for (const auto& cid : node.children) {
    if (const auto it = by_id.find(cid); it != by_id.end()) {
      EmitNodeSpecTree(*it->second, by_id, visited, depth + 1, out);
    }
  }
}

} // namespace

std::string SuggestDesignComponentName(std::string_view title) {
  std::string out;
  bool cap = true;
  for (unsigned char ch : title) {
    if (std::isalnum(ch)) {
      out.push_back(static_cast<char>(cap ? std::toupper(ch) : ch));
      cap = false;
    } else {
      cap = true;
    }
    if (out.size() >= 36) break;
  }
  if (out.empty() || std::isdigit(static_cast<unsigned char>(out.front()))) {
    out = "DesignScreen" + out;
  }
  if (!out.ends_with("View") && !out.ends_with("Screen")) out += "View";
  return out;
}

std::string SuggestDesignCodePath(std::string_view title, DesignCodeTarget target) {
  const auto slug = SlugFromTitle(title);
  if (target == DesignCodeTarget::ReactTsx) {
    return "src/components/" + SuggestDesignComponentName(title) + ".tsx";
  }
  return "src/ui/" + slug + "_view.cpp";
}

std::string BuildDesignHuxerUIScaffold(const DesignBoard& board, std::string_view component_name) {
  const std::string fn_name = component_name.empty()
      ? SuggestDesignComponentName(board.title)
      : std::string(component_name);
  std::map<std::string_view, const DesignNode*> by_id;
  const auto roots = RootNodes(board, by_id);

  std::ostringstream out;
  out << "// Generated from A2UI Design: " << board.title << "\n";
  if (!board.theme.accent.empty() || !board.theme.palette.empty()) {
    out << "// Theme: appearance=" << board.theme.appearance
        << ", palette=" << board.theme.palette;
    if (!board.theme.accent.empty()) out << ", accent=" << board.theme.accent;
    if (!board.theme.accent_secondary.empty()) out << ", accent_secondary=" << board.theme.accent_secondary;
    out << "\n";
  }
  out << "#include <huxerui/huxerui.h>\n\n";
  out << "namespace ui {\n\n";
  out << "[[huxerui::composable]]\n";
  out << "huxerui::View " << fn_name << "() {\n";
  out << "  using namespace huxerui;\n";
  out << "  const auto& colors = UseTheme().colors;\n";

  std::map<std::string_view, std::string> state_vars;
  EmitStateDecls(board, out, state_vars);
  out << "\n  return ScrollView(\n";

  std::set<std::string_view> visited;
  if (roots.size() == 1) {
    EmitNodeExpr(*roots.front(), by_id, state_vars, visited, 2, out);
    out << "\n";
  } else {
    out << "    Column{\n";
    for (std::size_t i = 0; i < roots.size(); ++i) {
      EmitNodeExpr(*roots[i], by_id, state_vars, visited, 3, out);
      if (i + 1 < roots.size()) out << ",";
      out << "\n";
    }
    out << "    }.With(Spacing(16.0F), Padding(20.0F), CrossAlign(CrossAxisAlignment::Stretch))\n";
  }
  out << "  ).With(Grow(), ScrollBar());\n";
  out << "}\n\n";
  out << "} // namespace ui\n";
  return out.str();
}

std::string BuildDesignToCodePrompt(const DesignBoard& board, const DesignToCodeRequest& request) {
  std::map<std::string_view, const DesignNode*> by_id;
  const auto roots = RootNodes(board, by_id);
  const auto component_name = SuggestDesignComponentName(board.title);
  const auto target_path = request.output_path.empty()
      ? SuggestDesignCodePath(board.title, request.target)
      : request.output_path;

  std::ostringstream out;
  out << "Implement the approved A2UI design \"" << board.title << "\" in this workspace.\n\n";
  out << "## Target\n";
  out << "- Stack: " << (request.target == DesignCodeTarget::HuxerUICpp
      ? "HuxerUI C++20 Composable (`[[huxerui::composable]]`)"
      : "React + TypeScript (TSX)") << "\n";
  out << "- Suggested output file: `" << target_path << "` (adapt to this workspace's existing directory layout and build files if appropriate)\n";
  out << "- Component name: `" << component_name << "`\n";
  if (!request.notes.empty()) {
    out << "- Additional instructions: " << request.notes << "\n";
  }

  out << "\n## Design Brief & Theme\n";
  out << "- Brief: " << board.brief << "\n";
  out << "- Appearance: " << board.theme.appearance << "\n";
  out << "- Palette: " << board.theme.palette << "\n";
  if (!board.theme.accent.empty()) out << "- Primary accent: " << board.theme.accent << "\n";
  if (!board.theme.accent_secondary.empty()) out << "- Secondary accent: " << board.theme.accent_secondary << "\n";

  out << "\n## Component Tree (A2UI)\n";
  std::set<std::string_view> visited;
  for (const auto* root : roots) {
    EmitNodeSpecTree(*root, by_id, visited, 0, out);
  }
  for (const auto& node : board.nodes) {
    if (!visited.contains(node.id)) {
      EmitNodeSpecTree(node, by_id, visited, 0, out);
    }
  }

  if (request.target == DesignCodeTarget::HuxerUICpp) {
    out << "\n## Reference HuxerUI C++20 Composable Scaffold\n";
    out << "Use this scaffold as a structural starting point and refine styling, responsive layout, validation, and wiring to match the workspace:\n\n";
    out << "```cpp\n" << BuildDesignHuxerUIScaffold(board, component_name) << "```\n";
  }

  out << "\n## Requirements\n";
  out << "1. Inspect the workspace structure, build configuration (e.g. CMakeLists.txt / package.json), and existing UI conventions first.\n";
  out << "2. Implement the complete interactive view faithful to the A2UI hierarchy, labels, states, and theme colors above.\n";
  out << "3. Wire the new file into the workspace build target cleanly without breaking existing code.\n";
  out << "4. Run the workspace build or tests to verify the implementation compiles cleanly.\n";
  return out.str();
}

} // namespace agentkit_preview
