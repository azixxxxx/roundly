#include "property_rollback.h"

#include <winrt/Windows.Foundation.Numerics.h>
#include <winrt/Windows.UI.h>

#include <algorithm>
#include <cmath>
#include <optional>

namespace roundly::tap {

namespace wux = winrt::Windows::UI::Xaml;
namespace wuc = winrt::Windows::UI::Composition;
namespace wf = winrt::Windows::Foundation;
namespace wfn = winrt::Windows::Foundation::Numerics;

PropertyRollbackJournal::PropertyRollbackJournal(IPropertyRollbackBackend* backend) noexcept
    : m_backend(backend) {
}

void PropertyRollbackJournal::set_backend(IPropertyRollbackBackend* backend) noexcept {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_backend = backend;
}

std::wstring PropertyRollbackJournal::make_composite_key(uint64_t elementHandle, const std::wstring& propKey) {
    return std::to_wstring(elementHandle) + L"|" + propKey;
}

bool PropertyRollbackJournal::set_property(
    uint64_t elementHandle,
    const std::wstring& propKey,
    const PropertyValue& newValue) noexcept {
    try {
        if (elementHandle == 0 || propKey.empty()) {
            return false;
        }

        const std::wstring key = make_composite_key(elementHandle, propKey);
        IPropertyRollbackBackend* backend = nullptr;
        bool needReadOrig = false;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            backend = m_backend;
            if (!backend) return false;
            needReadOrig = (m_propIndex.find(key) == m_propIndex.end());
        }

        if (needReadOrig) {
            PropertyValue orig{};
            if (!backend->read_local_value(elementHandle, propKey, orig)) {
                return false;
            }
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_propIndex.find(key) == m_propIndex.end()) {
                m_propIndex.emplace(key, m_propLog.size());
                m_propLog.push_back(PropEntry{ elementHandle, propKey, std::move(orig) });
            }
        }

        const bool applied = (newValue.isUnset)
            ? backend->clear_value(elementHandle, propKey)
            : backend->set_value(elementHandle, propKey, newValue);
        if (applied) {
            std::lock_guard<std::mutex> lock(m_mutex);
            auto it = m_propIndex.find(key);
            if (it != m_propIndex.end() && it->second < m_propLog.size()) {
                auto& entry = m_propLog[it->second];
                entry.lastWrittenValue = newValue;
                entry.ownsValue = true;
            }
        }
        return applied;
    } catch (...) {
        return false;
    }
}

bool PropertyRollbackJournal::set_child_visual(uint64_t elementHandle, const std::any& newVisual) noexcept {
    try {
        if (elementHandle == 0) {
            return false;
        }

        IPropertyRollbackBackend* backend = nullptr;
        bool needReadOrig = false;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            backend = m_backend;
            if (!backend) return false;
            needReadOrig = (m_visualIndex.find(elementHandle) == m_visualIndex.end());
        }

        if (needReadOrig) {
            std::any origVis;
            if (!backend->get_child_visual(elementHandle, origVis)) {
                return false;
            }
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_visualIndex.find(elementHandle) == m_visualIndex.end()) {
                m_visualIndex.emplace(elementHandle, m_visualLog.size());
                m_visualLog.push_back(VisualEntry{ elementHandle, std::move(origVis) });
            }
        }

        const bool applied = backend->set_child_visual(elementHandle, newVisual);
        if (applied) {
            std::lock_guard<std::mutex> lock(m_mutex);
            auto it = m_visualIndex.find(elementHandle);
            if (it != m_visualIndex.end() && it->second < m_visualLog.size()) {
                auto& entry = m_visualLog[it->second];
                entry.lastWrittenVisual = newVisual;
                entry.ownsVisual = true;
            }
        }
        return applied;
    } catch (...) {
        return false;
    }
}

void PropertyRollbackJournal::forget_element(uint64_t elementHandle) noexcept {
    try {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (elementHandle == 0) return;

        // Rebuild property log and index without the removed element
        std::vector<PropEntry> newPropLog;
        newPropLog.reserve(m_propLog.size());
        m_propIndex.clear();
        for (auto& entry : m_propLog) {
            if (entry.elementHandle == elementHandle) continue;
            m_propIndex.emplace(make_composite_key(entry.elementHandle, entry.propKey), newPropLog.size());
            newPropLog.push_back(std::move(entry));
        }
        m_propLog = std::move(newPropLog);

        // Rebuild visual log and index without the removed element
        std::vector<VisualEntry> newVisualLog;
        newVisualLog.reserve(m_visualLog.size());
        m_visualIndex.clear();
        for (auto& entry : m_visualLog) {
            if (entry.elementHandle == elementHandle) continue;
            m_visualIndex.emplace(entry.elementHandle, newVisualLog.size());
            newVisualLog.push_back(std::move(entry));
        }
        m_visualLog = std::move(newVisualLog);
    } catch (...) {
    }
}

RollbackStats PropertyRollbackJournal::rollback_element(uint64_t elementHandle) noexcept {
    RollbackStats stats{};
    try {
        std::vector<PropEntry> propsToRestore;
        std::vector<VisualEntry> visualsToRestore;
        IPropertyRollbackBackend* backend = nullptr;

        {
            std::lock_guard<std::mutex> lock(m_mutex);
            backend = m_backend;

            std::vector<PropEntry> keepProps;
            keepProps.reserve(m_propLog.size());
            m_propIndex.clear();
            for (auto& entry : m_propLog) {
                if (entry.elementHandle == elementHandle) {
                    propsToRestore.push_back(std::move(entry));
                } else {
                    m_propIndex.emplace(make_composite_key(entry.elementHandle, entry.propKey), keepProps.size());
                    keepProps.push_back(std::move(entry));
                }
            }
            m_propLog = std::move(keepProps);

            std::vector<VisualEntry> keepVisuals;
            keepVisuals.reserve(m_visualLog.size());
            m_visualIndex.clear();
            for (auto& entry : m_visualLog) {
                if (entry.elementHandle == elementHandle) {
                    visualsToRestore.push_back(std::move(entry));
                } else {
                    m_visualIndex.emplace(entry.elementHandle, keepVisuals.size());
                    keepVisuals.push_back(std::move(entry));
                }
            }
            m_visualLog = std::move(keepVisuals);
        }

        if (!backend) return stats;

        for (auto it = visualsToRestore.rbegin(); it != visualsToRestore.rend(); ++it) {
            if (!it->ownsVisual) continue;
            std::any currentVisual;
            if (!backend->get_child_visual(it->elementHandle, currentVisual) ||
                !backend->visuals_equal(currentVisual, it->lastWrittenVisual)) continue;
            if (backend->set_child_visual(it->elementHandle, it->originalVisual)) {
                ++stats.restoredVisuals;
            } else {
                ++stats.failedOps;
            }
        }

        for (auto it = propsToRestore.rbegin(); it != propsToRestore.rend(); ++it) {
            if (!it->ownsValue) continue;
            PropertyValue current{};
            if (!backend->read_local_value(it->elementHandle, it->propKey, current)) {
                ++stats.failedOps;
                continue;
            }
            if (!backend->values_equal(current, it->lastWrittenValue)) continue;
            if (it->originalValue.isUnset) {
                if (backend->clear_value(it->elementHandle, it->propKey)) {
                    ++stats.clearedValues;
                } else {
                    ++stats.failedOps;
                }
            } else {
                if (backend->set_value(it->elementHandle, it->propKey, it->originalValue)) {
                    ++stats.restoredValues;
                } else {
                    ++stats.failedOps;
                }
            }
        }
    } catch (...) {
        ++stats.failedOps;
    }
    return stats;
}

RollbackStats PropertyRollbackJournal::rollback_all() noexcept {
    RollbackStats stats{};
    try {
        std::vector<PropEntry> props;
        std::vector<VisualEntry> visuals;
        IPropertyRollbackBackend* backend = nullptr;

        {
            std::lock_guard<std::mutex> lock(m_mutex);
            backend = m_backend;
            props.swap(m_propLog);
            m_propIndex.clear();
            visuals.swap(m_visualLog);
            m_visualIndex.clear();
        }

        if (!backend) return stats;

        // Restore child visuals (LIFO)
        for (auto it = visuals.rbegin(); it != visuals.rend(); ++it) {
            if (!it->ownsVisual) continue;
            std::any currentVisual;
            if (!backend->get_child_visual(it->elementHandle, currentVisual) ||
                !backend->visuals_equal(currentVisual, it->lastWrittenVisual)) continue;
            if (backend->set_child_visual(it->elementHandle, it->originalVisual)) {
                ++stats.restoredVisuals;
            } else {
                ++stats.failedOps;
            }
        }

        // Restore dependency properties (LIFO)
        for (auto it = props.rbegin(); it != props.rend(); ++it) {
            if (!it->ownsValue) continue;
            PropertyValue current{};
            if (!backend->read_local_value(it->elementHandle, it->propKey, current)) {
                ++stats.failedOps;
                continue;
            }
            if (!backend->values_equal(current, it->lastWrittenValue)) continue;
            if (it->originalValue.isUnset) {
                if (backend->clear_value(it->elementHandle, it->propKey)) {
                    ++stats.clearedValues;
                } else {
                    ++stats.failedOps;
                }
            } else {
                if (backend->set_value(it->elementHandle, it->propKey, it->originalValue)) {
                    ++stats.restoredValues;
                } else {
                    ++stats.failedOps;
                }
            }
        }
    } catch (...) {
        ++stats.failedOps;
    }
    return stats;
}

size_t PropertyRollbackJournal::tracked_property_count() const noexcept {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_propLog.size();
}

size_t PropertyRollbackJournal::tracked_visual_count() const noexcept {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_visualLog.size();
}

bool PropertyRollbackJournal::has_property(uint64_t elementHandle, const std::wstring& propKey) const noexcept {
    try {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_propIndex.find(make_composite_key(elementHandle, propKey)) != m_propIndex.end();
    } catch (...) {
        return false;
    }
}

bool PropertyRollbackJournal::has_element(uint64_t elementHandle) const noexcept {
    try {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (const auto& e : m_propLog) {
            if (e.elementHandle == elementHandle) return true;
        }
        for (const auto& e : m_visualLog) {
            if (e.elementHandle == elementHandle) return true;
        }
    } catch (...) {
    }
    return false;
}

// ============================================================================
// XamlPropertyRollbackBackend
// ============================================================================

void XamlPropertyRollbackBackend::register_property(
    const std::wstring& propKey,
    const wux::DependencyProperty& dp) noexcept {
    try {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_properties.insert_or_assign(propKey, dp);
    } catch (...) {
    }
}

void XamlPropertyRollbackBackend::register_element(
    uint64_t elementHandle,
    const wux::DependencyObject& obj) noexcept {
    try {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_elements.insert_or_assign(elementHandle, obj);
    } catch (...) {
    }
}

void XamlPropertyRollbackBackend::unregister_element(uint64_t elementHandle) noexcept {
    try {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_elements.erase(elementHandle);
    } catch (...) {
    }
}

void XamlPropertyRollbackBackend::clear_elements() noexcept {
    try {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_elements.clear();
    } catch (...) {
    }
}

wux::DependencyObject XamlPropertyRollbackBackend::find_element(uint64_t handle) const noexcept {
    try {
        std::lock_guard<std::mutex> lock(m_mutex);
        auto it = m_elements.find(handle);
        if (it != m_elements.end()) return it->second;
    } catch (...) {
    }
    return nullptr;
}

wux::DependencyProperty XamlPropertyRollbackBackend::find_property(const std::wstring& propKey) const noexcept {
    try {
        std::lock_guard<std::mutex> lock(m_mutex);
        auto it = m_properties.find(propKey);
        if (it != m_properties.end()) return it->second;
    } catch (...) {
    }
    return nullptr;
}

bool XamlPropertyRollbackBackend::read_local_value(
    uint64_t elementHandle,
    const std::wstring& propKey,
    PropertyValue& outValue) noexcept {
    try {
        if (propKey == kPropVisualTranslation) {
            auto obj = find_element(elementHandle);
            if (!obj) return false;
            auto uie = obj.try_as<wux::UIElement>();
            if (!uie) return false;
            auto vis = wux::Hosting::ElementCompositionPreview::GetElementVisual(uie);
            if (!vis) return false;
            wfn::float3 translation{ 0.0f, 0.0f, 0.0f };
            const auto status = vis.Properties().TryGetVector3(L"Translation", translation);
            if (status == wuc::CompositionGetValueStatus::Succeeded) {
                outValue = PropertyValue::from(winrt::box_value(translation).as<wf::IInspectable>());
            } else {
                outValue = PropertyValue::unset();
            }
            return true;
        }
        auto obj = find_element(elementHandle);
        auto dp = find_property(propKey);
        if (!obj || !dp) return false;

        wf::IInspectable local = obj.ReadLocalValue(dp);
        wf::IInspectable unset = wux::DependencyProperty::UnsetValue();
        if (!local || winrt::get_abi(local) == winrt::get_abi(unset) || local == unset) {
            outValue = PropertyValue::unset();
        } else {
            outValue = PropertyValue::from(local);
        }
        return true;
    } catch (...) {
        return false;
    }
}

bool XamlPropertyRollbackBackend::set_value(
    uint64_t elementHandle,
    const std::wstring& propKey,
    const PropertyValue& value) noexcept {
    try {
        if (propKey == kPropVisualTranslation) {
            auto obj = find_element(elementHandle);
            if (!obj) return false;
            auto uie = obj.try_as<wux::UIElement>();
            if (!uie) return false;
            auto vis = wux::Hosting::ElementCompositionPreview::GetElementVisual(uie);
            if (!vis) return false;
            wfn::float3 translation{ 0.0f, 0.0f, 0.0f };
            if (!value.isUnset) {
                if (const auto* insp = std::any_cast<wf::IInspectable>(&value.payload)) {
                    if (*insp) {
                        translation = winrt::unbox_value<wfn::float3>(*insp);
                    }
                }
            }
            vis.StopAnimation(L"Translation");
            vis.Properties().InsertVector3(L"Translation", translation);
            return true;
        }
        auto obj = find_element(elementHandle);
        auto dp = find_property(propKey);
        if (!obj || !dp) return false;

        if (value.isUnset) {
            obj.ClearValue(dp);
            return true;
        }
        const auto* insp = std::any_cast<wf::IInspectable>(&value.payload);
        if (!insp) return false;
        obj.SetValue(dp, *insp);
        return true;
    } catch (...) {
        return false;
    }
}

bool XamlPropertyRollbackBackend::clear_value(
    uint64_t elementHandle,
    const std::wstring& propKey) noexcept {
    try {
        if (propKey == kPropVisualTranslation) {
            auto obj = find_element(elementHandle);
            if (!obj) return false;
            auto uie = obj.try_as<wux::UIElement>();
            if (!uie) return false;
            auto vis = wux::Hosting::ElementCompositionPreview::GetElementVisual(uie);
            if (!vis) return false;
            // Unconditional reset so no stuck Translation survives rollback/detach/reset.
            vis.StopAnimation(L"Translation");
            vis.Properties().InsertVector3(L"Translation", wfn::float3{ 0.0f, 0.0f, 0.0f });
            return true;
        }
        auto obj = find_element(elementHandle);
        auto dp = find_property(propKey);
        if (!obj || !dp) return false;
        obj.ClearValue(dp);
        return true;
    } catch (...) {
        return false;
    }
}

bool XamlPropertyRollbackBackend::get_child_visual(uint64_t elementHandle, std::any& outVisual) noexcept {
    try {
        auto obj = find_element(elementHandle);
        if (!obj) return false;
        auto uie = obj.try_as<wux::UIElement>();
        if (!uie) return false;

        wuc::Visual vis = wux::Hosting::ElementCompositionPreview::GetElementChildVisual(uie);
        outVisual = vis;
        return true;
    } catch (...) {
        return false;
    }
}

bool XamlPropertyRollbackBackend::set_child_visual(uint64_t elementHandle, const std::any& visual) noexcept {
    try {
        auto obj = find_element(elementHandle);
        if (!obj) return false;
        auto uie = obj.try_as<wux::UIElement>();
        if (!uie) return false;

        wuc::Visual vis{ nullptr };
        if (visual.has_value()) {
            if (const auto* ptr = std::any_cast<wuc::Visual>(&visual)) {
                vis = *ptr;
            }
        }
        wux::Hosting::ElementCompositionPreview::SetElementChildVisual(uie, vis);
        return true;
    } catch (...) {
        return false;
    }
}

namespace {

bool float_values_equal(float a, float b) noexcept {
    if (std::isnan(a) && std::isnan(b)) return true;
    return a == b;
}

bool double_values_equal(double a, double b) noexcept {
    if (std::isnan(a) && std::isnan(b)) return true;
    return a == b;
}

template <typename T, typename Eq>
std::optional<bool> try_compare_boxed_ref(
    const wf::IInspectable& a,
    const wf::IInspectable& b,
    Eq&& eq) noexcept {
    try {
        const auto ra = a.try_as<wf::IReference<T>>();
        const auto rb = b.try_as<wf::IReference<T>>();
        if (ra && rb) {
            return eq(ra.Value(), rb.Value());
        }
        if (ra || rb) {
            return false;
        }
    } catch (...) {
    }
    return std::nullopt;
}

} // namespace

bool XamlPropertyRollbackBackend::values_equal(const PropertyValue& a, const PropertyValue& b) const noexcept {
    if (a.isUnset != b.isUnset || a.payload.type() != b.payload.type()) return false;
    if (a.isUnset) return true;
    const auto* ai = std::any_cast<wf::IInspectable>(&a.payload);
    const auto* bi = std::any_cast<wf::IInspectable>(&b.payload);
    if (!ai || !bi) return false;
    try {
        if (!*ai || !*bi) return !*ai && !*bi;
        if (winrt::get_abi(*ai) == winrt::get_abi(*bi)) return true;

        // Compare boxed WinRT IPropertyValue scalars by actual value rather than COM pointer identity.
        const auto pa = ai->try_as<wf::IPropertyValue>();
        const auto pb = bi->try_as<wf::IPropertyValue>();
        if (pa && pb) {
            const auto ta = pa.Type();
            const auto tb = pb.Type();
            if (ta != tb) return false;
            switch (ta) {
                case wf::PropertyType::Empty:
                    return true;
                case wf::PropertyType::UInt8:
                    return pa.GetUInt8() == pb.GetUInt8();
                case wf::PropertyType::Int16:
                    return pa.GetInt16() == pb.GetInt16();
                case wf::PropertyType::UInt16:
                    return pa.GetUInt16() == pb.GetUInt16();
                case wf::PropertyType::Int32:
                    return pa.GetInt32() == pb.GetInt32();
                case wf::PropertyType::UInt32:
                    return pa.GetUInt32() == pb.GetUInt32();
                case wf::PropertyType::Int64:
                    return pa.GetInt64() == pb.GetInt64();
                case wf::PropertyType::UInt64:
                    return pa.GetUInt64() == pb.GetUInt64();
                case wf::PropertyType::Single:
                    return float_values_equal(pa.GetSingle(), pb.GetSingle());
                case wf::PropertyType::Double:
                    return double_values_equal(pa.GetDouble(), pb.GetDouble());
                case wf::PropertyType::Char16:
                    return pa.GetChar16() == pb.GetChar16();
                case wf::PropertyType::Boolean:
                    return pa.GetBoolean() == pb.GetBoolean();
                case wf::PropertyType::String:
                    return pa.GetString() == pb.GetString();
                case wf::PropertyType::Guid:
                    return pa.GetGuid() == pb.GetGuid();
                case wf::PropertyType::Point: {
                    const auto va = pa.GetPoint();
                    const auto vb = pb.GetPoint();
                    return float_values_equal(va.X, vb.X) && float_values_equal(va.Y, vb.Y);
                }
                case wf::PropertyType::Size: {
                    const auto va = pa.GetSize();
                    const auto vb = pb.GetSize();
                    return float_values_equal(va.Width, vb.Width) && float_values_equal(va.Height, vb.Height);
                }
                case wf::PropertyType::Rect: {
                    const auto va = pa.GetRect();
                    const auto vb = pb.GetRect();
                    return float_values_equal(va.X, vb.X) &&
                           float_values_equal(va.Y, vb.Y) &&
                           float_values_equal(va.Width, vb.Width) &&
                           float_values_equal(va.Height, vb.Height);
                }
                default:
                    break;
            }
        }

        // Common boxed WinRT structs and enums (IReference<T>) used across XAML DPs.
        if (auto r = try_compare_boxed_ref<wux::Visibility>(*ai, *bi,
                [](const wux::Visibility& x, const wux::Visibility& y) noexcept { return x == y; })) {
            return *r;
        }
        if (auto r = try_compare_boxed_ref<wux::HorizontalAlignment>(*ai, *bi,
                [](const wux::HorizontalAlignment& x, const wux::HorizontalAlignment& y) noexcept { return x == y; })) {
            return *r;
        }
        if (auto r = try_compare_boxed_ref<wux::VerticalAlignment>(*ai, *bi,
                [](const wux::VerticalAlignment& x, const wux::VerticalAlignment& y) noexcept { return x == y; })) {
            return *r;
        }
        if (auto r = try_compare_boxed_ref<winrt::Windows::UI::Color>(*ai, *bi,
                [](const winrt::Windows::UI::Color& x, const winrt::Windows::UI::Color& y) noexcept {
                    return x.A == y.A && x.R == y.R && x.G == y.G && x.B == y.B;
                })) {
            return *r;
        }
        if (auto r = try_compare_boxed_ref<wux::Thickness>(*ai, *bi,
                [](const wux::Thickness& x, const wux::Thickness& y) noexcept {
                    return double_values_equal(x.Left, y.Left) &&
                           double_values_equal(x.Top, y.Top) &&
                           double_values_equal(x.Right, y.Right) &&
                           double_values_equal(x.Bottom, y.Bottom);
                })) {
            return *r;
        }
        if (auto r = try_compare_boxed_ref<wux::CornerRadius>(*ai, *bi,
                [](const wux::CornerRadius& x, const wux::CornerRadius& y) noexcept {
                    return double_values_equal(x.TopLeft, y.TopLeft) &&
                           double_values_equal(x.TopRight, y.TopRight) &&
                           double_values_equal(x.BottomRight, y.BottomRight) &&
                           double_values_equal(x.BottomLeft, y.BottomLeft);
                })) {
            return *r;
        }
        if (auto r = try_compare_boxed_ref<wfn::float3>(*ai, *bi,
                [](const wfn::float3& x, const wfn::float3& y) noexcept {
                    return float_values_equal(x.x, y.x) &&
                           float_values_equal(x.y, y.y) &&
                           float_values_equal(x.z, y.z);
                })) {
            return *r;
        }

        return *ai == *bi;
    } catch (...) {
        return false;
    }
}

bool XamlPropertyRollbackBackend::visuals_equal(const std::any& a, const std::any& b) const noexcept {
    if (a.type() != typeid(wuc::Visual) || b.type() != typeid(wuc::Visual)) return false;
    try {
        const auto av = std::any_cast<wuc::Visual>(a);
        const auto bv = std::any_cast<wuc::Visual>(b);
        return winrt::get_abi(av) == winrt::get_abi(bv) || av == bv;
    } catch (...) {
        return false;
    }
}

} // namespace roundly::tap
