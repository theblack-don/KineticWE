#pragma once

#include "kinetic-settings/src/compositor_dbus.h"
#include "kinetic-settings/src/kineticwe_kwe.h"

#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_set>
#include <variant>
#include <vector>

class Flex;
class Node;

// The Scratchpad settings page: a single collapsible "Scratchpad" card holding
// the [Scratchpad] Enabled master switch and the scratchpaddim effect's
// DimEnabled / DimStrength keys.
//
// [Scratchpad] keys are read in three places; keep the defaults in sync:
//   - ScratchpadController (src/scratchpad/scratchpadcontroller.cpp): Enabled=true
//   - scratchpaddim effect (src/plugins/scratchpaddim/scratchpaddim.cpp):
//     Enabled=true, DimEnabled=true, DimStrength=30 (percent, clamped 0..80)
//   - this page (scratchpad_page.cpp): Enabled=true, DimEnabled=true, DimStrength=30
//
// Edits are STAGED (in-memory) and only reach kineticwe.kwe when the window's
// Apply button calls applyAll(), the same contract as BlurPage. Dependent rows
// (Dim background, Dim strength) are rendered disabled while the setting they
// depend on is off, using the effective (staged-or-saved) value.
class ScratchpadPage {
public:
  using Value = std::variant<bool, int>;

  struct Filter {
    std::string searchQuery;
    bool showAdvanced = false;
    bool showOverriddenOnly = false;
  };

  struct Callbacks {
    std::function<void()> requestRebuild;
    std::function<void(std::string keyPath)> armReset;
    std::function<void(std::string keyPath)> confirmReset;
  };

  explicit ScratchpadPage(class SessionBus& bus);

  // Rebuilds the page node. `armedResetKey` is the "group.key" path whose Reset
  // button was clicked once and is waiting for the confirming second click.
  std::unique_ptr<Node>
  build(float scale, const Filter& filter, std::string_view armedResetKey, const Callbacks& callbacks);

  // "group.key" paths of every resettable setting on the page (Reset Page scope).
  [[nodiscard]] std::vector<std::string> resettableKeyPaths() const;

  // Stages one setting back at its default (nothing is written until Apply).
  void resetKeyPath(std::string_view path);
  // Stages every setting back at its default.
  void resetAll();

  // True while unapplied (staged) edits exist — drives the window's Apply button.
  [[nodiscard]] bool hasPending() const noexcept { return !m_pending.empty(); }

  // Writes every staged edit to kineticwe.kwe, then applies it live:
  // requestReconfigure() when [Scratchpad] Enabled changed (Workspace::reconfigure
  // re-reads the ScratchpadController config) and reconfigureEffect("scratchpaddim").
  // Returns false when the file write failed — staged edits are kept for retry.
  bool applyAll();

  // Force the next build() to re-read the config file from disk, discarding any
  // staged edits.
  void reloadFromDisk() noexcept {
    m_loaded = false;
    m_pending.clear();
  }

private:
  enum class ControlKind {
    Toggle,
    Slider,
  };

  struct Field {
    std::string_view group; // .kwe group: "Scratchpad"
    std::string_view key;   // .kwe key
    ControlKind control = ControlKind::Toggle;
    std::string_view title;
    std::string_view subtitle;
    bool advanced = false;
    // Slider bounds (values are stored as ints).
    double minValue = 0.0;
    double maxValue = 100.0;
    double step = 1.0;
    std::string_view unit; // suffix shown next to a slider value
    Value fallback;        // compiled-in default (override detection)
    // "group.key" paths of bool fields that must all be on for this row to be
    // interactive; otherwise the row renders disabled.
    std::vector<std::string_view> dependsOn;
  };

  static const std::vector<Field>& fields();

  [[nodiscard]] static Value defaultValue(const Field& field);
  [[nodiscard]] static std::string keyPath(const Field& field);
  [[nodiscard]] static const Field* findField(std::string_view path);
  [[nodiscard]] static bool valuesEqual(const Value& a, const Value& b);
  [[nodiscard]] static bool equalsDefault(const Field& field, const Value& value);

  void ensureLoaded();
  [[nodiscard]] Value fileBackedValue(const Field& field) const;
  [[nodiscard]] Value effectiveValue(const Field& field) const;
  [[nodiscard]] bool overridden(const Field& field) const;
  [[nodiscard]] bool fieldEnabled(const Field& field) const;
  [[nodiscard]] bool matchesFilter(const Field& field, const Filter& filter) const;

  void writeValue(const Field& field, const Value& value);
  void stage(const Field& field, const Value& value);
  void stageAndRebuild(const Field& field, const Value& value, const Callbacks& callbacks);

  [[nodiscard]] std::unique_ptr<Node>
  buildControl(const Field& field, bool enabled, float scale, const Callbacks& callbacks);
  void addSettingRow(
      Flex& parent, const Field& field, float scale, std::string_view armedResetKey, const Callbacks& callbacks
  );

  CompositorDbus m_dbus;
  KineticweKwe m_config;
  bool m_loaded = false;
  // Edits staged by the controls, keyed by "group.key"; flushed by applyAll().
  std::map<std::string, Value> m_pending;
  std::unordered_set<std::string> m_expandedGroups;
  bool m_expandedInitialized = false;
};
