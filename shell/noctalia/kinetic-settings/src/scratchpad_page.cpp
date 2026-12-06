#include "scratchpad_page.h"

#include "core/log.h"
#include "dbus/session_bus.h"
#include "i18n/i18n.h"
#include "kinetic-settings/src/section_card.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/glyph.h"
#include "ui/controls/label.h"
#include "ui/controls/slider.h"
#include "ui/controls/toggle.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "util/string_utils.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <format>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace {

  constexpr Logger kLog("kinetic-settings");

  // Matches upstream's settings description wrapping budget.
  constexpr int kSettingDescriptionMaxLines = 5;

  // Markup-free label helper mirroring settings::makeLabel.
  [[nodiscard]] std::unique_ptr<Label>
  makeLabel(std::string_view text, float fontSize, const ColorSpec& color, FontWeight fontWeight = FontWeight::Normal) {
    return ui::label({
        .text = std::string(text),
        .fontSize = fontSize,
        .fontWeight = fontWeight,
        .color = color,
    });
  }

  // Status pill ("Override" / "Advanced"); a module-local re-implementation of
  // SettingsControlFactory::makeStatusBadge (same as the other pages).
  [[nodiscard]] std::unique_ptr<Flex>
  makeStatusBadge(std::string_view label, const ColorSpec& fill, const ColorSpec& color, float scale) {
    return ui::row(
        {
            .align = FlexAlign::Center,
            .gap = 0.0F,
            .paddingV = 0.0F,
            .paddingH = Style::spaceXs * scale,
            .fill = fill,
            .radius = Style::scaledRadiusSm(scale),
        },
        makeLabel(label, Style::fontSizeCaption * scale, color, FontWeight::Bold)
    );
  }

  [[nodiscard]] std::unique_ptr<Flex> makeOverrideBadge(float scale) {
    return makeStatusBadge(
        i18n::tr("settings.badges.override"), colorSpecFromRole(ColorRole::Primary, 0.15F),
        colorSpecFromRole(ColorRole::Primary), scale
    );
  }

  [[nodiscard]] std::unique_ptr<Flex> makeAdvancedBadge(float scale) {
    return makeStatusBadge(
        i18n::tr("settings.badges.advanced"), colorSpecFromRole(ColorRole::OnSurfaceVariant, 0.12F),
        colorSpecFromRole(ColorRole::OnSurfaceVariant), scale
    );
  }

  // The two-stage Reset action shown next to overridden settings: the first
  // click arms it, the second confirms (upstream makeGroupedResetButton).
  [[nodiscard]] std::unique_ptr<Button>
  makeResetButton(std::string path, bool pendingConfirmation, float scale, const ScratchpadPage::Callbacks& callbacks) {
    return ui::button({
        .text = i18n::tr(pendingConfirmation ? "settings.actions.confirm-reset" : "settings.actions.reset"),
        .fontSize = Style::fontSizeCaption * scale,
        .variant = pendingConfirmation ? ButtonVariant::Destructive : ButtonVariant::Ghost,
        .minHeight = Style::controlHeightSm * scale,
        .paddingV = Style::spaceXs * scale,
        .paddingH = Style::spaceSm * scale,
        .radius = Style::scaledRadiusMd(scale),
        .onClick = [path = std::move(path), pendingConfirmation, callbacks]() mutable {
          if (!pendingConfirmation) {
            if (callbacks.armReset) {
              callbacks.armReset(std::move(path));
            }
            return;
          }
          if (callbacks.confirmReset) {
            callbacks.confirmReset(std::move(path));
          }
        },
    });
  }

  [[nodiscard]] std::string joinKeyPath(std::string_view group, std::string_view key) {
    return std::string(group) + '.' + std::string(key);
  }

} // namespace

ScratchpadPage::ScratchpadPage(SessionBus& bus) : m_dbus(bus) {}

// ---------------------------------------------------------------------------
// Schema. [Scratchpad] keys are read in three places; keep the defaults in sync:
//   - ScratchpadController (src/scratchpad/scratchpadcontroller.cpp): Enabled=true
//   - scratchpaddim effect (src/plugins/scratchpaddim/scratchpaddim.cpp):
//     Enabled=true, DimEnabled=true, DimStrength=30 (percent, clamped 0..80)
//   - this page: Enabled=true, DimEnabled=true, DimStrength=30 (0..80, step 5)
// ---------------------------------------------------------------------------

namespace {

  constexpr std::string_view kGroup = "Scratchpad";
  constexpr std::string_view kEnabledPath = "Scratchpad.Enabled";
  constexpr std::string_view kDimEnabledPath = "Scratchpad.DimEnabled";
  constexpr std::string_view kDimEffect = "scratchpaddim";

} // namespace

const std::vector<ScratchpadPage::Field>& ScratchpadPage::fields() {
  static const std::vector<Field> table = [] {
    std::vector<Field> f;
    f.push_back(
        Field{
            .group = kGroup,
            .key = "Enabled",
            .control = ControlKind::Toggle,
            .title = "Enable scratchpads",
            .subtitle = "Hide windows in a scratchpad and summon them with a shortcut. When off, pad windows return "
                        "to their desktops and scratchpad shortcuts do nothing.",
            .fallback = Value{true},
        }
    );
    f.push_back(
        Field{
            .group = kGroup,
            .key = "DimEnabled",
            .control = ControlKind::Toggle,
            .title = "Dim background",
            .subtitle = "Darken everything else on the screen while a scratchpad is shown.",
            .fallback = Value{true},
            .dependsOn = {kEnabledPath},
        }
    );
    f.push_back(
        Field{
            .group = kGroup,
            .key = "DimStrength",
            .control = ControlKind::Slider,
            .title = "Dim strength",
            .subtitle = "How dark the rest of the screen gets while a scratchpad is shown.",
            .minValue = 0.0,
            .maxValue = 80.0,
            .step = 5.0,
            .unit = "%",
            .fallback = Value{30},
            .dependsOn = {kEnabledPath, kDimEnabledPath},
        }
    );
    return f;
  }();
  return table;
}

// ---------------------------------------------------------------------------
// Values: defaults, effective (config-backed) state, override detection.
// ---------------------------------------------------------------------------

std::string ScratchpadPage::keyPath(const Field& field) { return joinKeyPath(field.group, field.key); }

const ScratchpadPage::Field* ScratchpadPage::findField(std::string_view path) {
  for (const auto& field : fields()) {
    if (path == keyPath(field)) {
      return &field;
    }
  }
  return nullptr;
}

ScratchpadPage::Value ScratchpadPage::defaultValue(const Field& field) { return field.fallback; }

bool ScratchpadPage::valuesEqual(const Value& a, const Value& b) { return a.index() == b.index() && a == b; }

bool ScratchpadPage::equalsDefault(const Field& field, const Value& value) {
  return valuesEqual(value, defaultValue(field));
}

void ScratchpadPage::ensureLoaded() {
  if (!m_loaded) {
    m_config.load();
    m_loaded = true;
  }
}

ScratchpadPage::Value ScratchpadPage::fileBackedValue(const Field& field) const {
  const Value fallback = defaultValue(field);
  return std::visit(
      [this, &field](const auto& fallbackValue) -> Value {
        using T = std::decay_t<decltype(fallbackValue)>;
        if constexpr (std::is_same_v<T, bool>) {
          return m_config.readBool(field.group, field.key, fallbackValue);
        } else {
          const int parsed = m_config.readInt(field.group, field.key, fallbackValue);
          return std::clamp(parsed, static_cast<int>(field.minValue), static_cast<int>(field.maxValue));
        }
      },
      fallback
  );
}

ScratchpadPage::Value ScratchpadPage::effectiveValue(const Field& field) const {
  const auto staged = m_pending.find(keyPath(field));
  if (staged != m_pending.end()) {
    return staged->second;
  }
  return fileBackedValue(field);
}

bool ScratchpadPage::overridden(const Field& field) const { return !equalsDefault(field, effectiveValue(field)); }

// A dependent row is interactive only while every bool field it depends on is
// on. Uses the effective (staged) value so toggling greys rows out immediately.
bool ScratchpadPage::fieldEnabled(const Field& field) const {
  for (const std::string_view path : field.dependsOn) {
    const Field* parent = findField(path);
    if (parent == nullptr) {
      continue;
    }
    const Value value = effectiveValue(*parent);
    if (const bool* on = std::get_if<bool>(&value); on != nullptr && !*on) {
      return false;
    }
  }
  return true;
}

bool ScratchpadPage::matchesFilter(const Field& field, const Filter& filter) const {
  if (!filter.showAdvanced && field.advanced) {
    return false;
  }
  if (filter.showOverriddenOnly && equalsDefault(field, effectiveValue(field))) {
    return false;
  }
  if (!filter.searchQuery.empty()) {
    const auto matches = [&filter](std::string_view text) {
      return StringUtils::containsInsensitive(text, filter.searchQuery);
    };
    if (!matches(field.title) && !matches(field.subtitle)) {
      return false;
    }
  }
  return true;
}

// ---------------------------------------------------------------------------
// Persistence: staged edits + Apply (BlurPage semantics).
// ---------------------------------------------------------------------------

void ScratchpadPage::writeValue(const Field& field, const Value& value) {
  if (equalsDefault(field, value)) {
    m_config.removeKey(field.group, field.key);
    return;
  }
  std::visit(
      [this, &field](const auto& v) {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<T, bool>) {
          m_config.setBool(field.group, field.key, v);
        } else {
          m_config.setInt(field.group, field.key, v);
        }
      },
      value
  );
}

void ScratchpadPage::stage(const Field& field, const Value& value) {
  ensureLoaded();
  const std::string path = keyPath(field);
  if (valuesEqual(value, fileBackedValue(field))) {
    m_pending.erase(path);
  } else {
    m_pending[path] = value;
  }
}

void ScratchpadPage::stageAndRebuild(const Field& field, const Value& value, const Callbacks& callbacks) {
  stage(field, value);
  if (callbacks.requestRebuild) {
    callbacks.requestRebuild();
  }
}

std::vector<std::string> ScratchpadPage::resettableKeyPaths() const {
  std::vector<std::string> paths;
  paths.reserve(fields().size());
  for (const auto& field : fields()) {
    paths.push_back(keyPath(field));
  }
  return paths;
}

void ScratchpadPage::resetKeyPath(std::string_view path) {
  if (const Field* field = findField(path)) {
    stage(*field, defaultValue(*field));
  }
}

void ScratchpadPage::resetAll() {
  for (const auto& field : fields()) {
    stage(field, defaultValue(field));
  }
}

bool ScratchpadPage::applyAll() {
  ensureLoaded();
  if (m_pending.empty()) {
    return true;
  }

  bool masterChanged = false;
  for (const auto& [path, value] : m_pending) {
    const Field* field = findField(path);
    if (field == nullptr) {
      continue;
    }
    writeValue(*field, value);
    if (path == kEnabledPath) {
      masterChanged = true;
    }
  }

  if (!m_config.save()) {
    kLog.warn("kinetic-settings: failed to write {}", KineticweKwe::defaultPath().string());
    return false;
  }

  // ScratchpadController also watches the file, but Workspace::reconfigure()
  // re-reads it explicitly so Enabled applies even if the notify is missed.
  if (masterChanged) {
    m_dbus.requestReconfigure();
  }
  // Every key on this page is also read by the dim effect.
  m_dbus.reconfigureEffect(std::string(kDimEffect));

  m_pending.clear();
  return true;
}

// ---------------------------------------------------------------------------
// Controls.
// ---------------------------------------------------------------------------

std::unique_ptr<Node>
ScratchpadPage::buildControl(const Field& field, bool enabled, float scale, const Callbacks& callbacks) {
  switch (field.control) {
  case ControlKind::Toggle: {
    const bool checked = std::get<bool>(effectiveValue(field));
    return ui::toggle({
        .checked = checked,
        .enabled = enabled,
        .scale = scale,
        .onChange = [this, field, callbacks](bool value) { stageAndRebuild(field, Value{value}, callbacks); },
    });
  }
  case ControlKind::Slider: {
    const int value = std::get<int>(effectiveValue(field));
    const double clamped = std::clamp(static_cast<double>(value), field.minValue, field.maxValue);
    Slider* sliderPtr = nullptr;
    Label* valuePtr = nullptr;
    auto slider = ui::slider({
        .out = &sliderPtr,
        .minValue = field.minValue,
        .maxValue = field.maxValue,
        .step = field.step,
        .value = clamped,
        .enabled = enabled,
        .trackHeight = Style::sliderTrackHeight * scale,
        .thumbSize = Style::sliderThumbSize * scale,
        .controlHeight = Style::controlHeight * scale,
        .width = Style::sliderDefaultWidth * scale,
    });
    auto valueLabel = ui::label({
        .out = &valuePtr,
        .text = std::format("{:.0f}{}", clamped, field.unit),
        .fontSize = Style::fontSizeCaption * scale,
        .color = colorSpecFromRole(ColorRole::OnSurfaceVariant),
        .minWidth = 52.0F * scale,
        .textAlign = TextAlign::End,
    });
    slider->setOnValueChanged([valuePtr, unit = field.unit](double next) {
      if (valuePtr != nullptr) {
        valuePtr->setText(std::format("{:.0f}{}", next, unit));
      }
    });
    slider->setOnDragEnd([this, field, sliderPtr, callbacks]() {
      if (sliderPtr != nullptr) {
        const double next = std::clamp(sliderPtr->value(), field.minValue, field.maxValue);
        stageAndRebuild(field, Value{static_cast<int>(std::llround(next))}, callbacks);
      }
    });
    return ui::row(
        {.align = FlexAlign::Center, .gap = Style::spaceSm * scale}, std::move(slider), std::move(valueLabel)
    );
  }
  }
  return ui::node({});
}

// One settings row in the Noctalia layout (see BlurPage::addSettingRow). A
// disabled row keeps its layout but its title is drawn in the muted role and
// its control is non-interactive with the toolkit's disabled rendering.
void ScratchpadPage::addSettingRow(
    Flex& parent, const Field& field, float scale, std::string_view armedResetKey, const Callbacks& callbacks
) {
  const std::string path = keyPath(field);
  const bool isOverridden = overridden(field);
  const bool enabled = fieldEnabled(field);

  auto titleRow = ui::row({
      .align = FlexAlign::Center,
      .gap = Style::spaceSm * scale,
      .fillWidth = true,
  });
  titleRow->addChild(makeLabel(
      field.title, Style::fontSizeBody * scale,
      colorSpecFromRole(enabled ? ColorRole::OnSurface : ColorRole::OnSurfaceVariant), FontWeight::Bold
  ));
  if (field.advanced) {
    titleRow->addChild(makeAdvancedBadge(scale));
  }
  titleRow->addChild(ui::spacer());

  auto copy = ui::column({.align = FlexAlign::Start, .gap = Style::spaceXs * scale, .flexGrow = 1.0F});
  copy->addChild(std::move(titleRow));
  if (!field.subtitle.empty()) {
    copy->addChild(
        ui::label({
            .text = std::string(field.subtitle),
            .fontSize = Style::fontSizeCaption * scale,
            .color = colorSpecFromRole(ColorRole::OnSurfaceVariant),
            .maxLines = kSettingDescriptionMaxLines,
        })
    );
  }

  auto actions = ui::row({.align = FlexAlign::Center, .gap = Style::spaceSm * scale});
  if (isOverridden) {
    actions->addChild(makeOverrideBadge(scale));
    actions->addChild(makeResetButton(path, armedResetKey == path, scale, callbacks));
  }
  actions->addChild(buildControl(field, enabled, scale, callbacks));

  auto row = ui::row(
      {.align = FlexAlign::Center,
       .justify = FlexJustify::SpaceBetween,
       .gap = Style::spaceXs * scale,
       .paddingV = 2.0F * scale,
       .fillWidth = true}
  );
  row->addChild(std::move(copy));
  row->addChild(std::move(actions));
  parent.addChild(std::move(row));
}

std::unique_ptr<Node>
ScratchpadPage::build(float scale, const Filter& filter, std::string_view armedResetKey, const Callbacks& callbacks) {
  ensureLoaded();

  auto root = ui::column({
      .align = FlexAlign::Stretch,
      .gap = Style::spaceSm * scale,
      .padding = Style::spaceLg * scale,
      .fill = clearColorSpec(),
      .fillWidth = true,
  });

  root->addChild(
      ui::row(
          {.align = FlexAlign::Center, .gap = Style::spaceSm * scale},
          ui::glyph({
              .glyph = "stack-2",
              .glyphSize = Style::fontSizeHeader * scale,
              .color = colorSpecFromRole(ColorRole::Primary),
          }),
          makeLabel(
              "Scratchpad", Style::fontSizeHeader * scale, colorSpecFromRole(ColorRole::Primary), FontWeight::Bold
          )
      )
  );

  std::vector<const Field*> matching;
  for (const auto& field : fields()) {
    if (matchesFilter(field, filter)) {
      matching.push_back(&field);
    }
  }

  if (matching.empty()) {
    if (!filter.searchQuery.empty()) {
      return nullptr;
    }
    root->addChild(makeLabel(
        "No settings match the current filters.", Style::fontSizeBody * scale,
        colorSpecFromRole(ColorRole::OnSurfaceVariant)
    ));
    return root;
  }

  const auto addDocsHint = [scale](Flex& parent) {
    parent.addChild(
        ui::label({
            .text = "Named scratchpads are configured in ~/.config/kineticwe/kineticwe.kwe — see docs/scratchpads.md.",
            .fontSize = Style::fontSizeCaption * scale,
            .color = colorSpecFromRole(ColorRole::OnSurfaceVariant),
            .maxLines = kSettingDescriptionMaxLines,
        })
    );
  };

  if (filter.searchQuery.empty()) {
    if (!m_expandedInitialized) {
      m_expandedInitialized = true;
      m_expandedGroups.insert("Scratchpad");
    }
    Flex* body = kinetic_settings::addCollapsibleSection(*root, "Scratchpad", "Scratchpad", m_expandedGroups, scale);
    for (const Field* field : matching) {
      addSettingRow(*body, *field, scale, armedResetKey, callbacks);
    }
    addDocsHint(*body);
  } else {
    root->addChild(
        makeLabel("Scratchpad", Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::Secondary), FontWeight::Bold)
    );
    for (const Field* field : matching) {
      addSettingRow(*root, *field, scale, armedResetKey, callbacks);
    }
  }

  return root;
}
