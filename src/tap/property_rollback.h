#pragma once

#include <Unknwn.h>
#include <Windows.h>

#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.UI.Composition.h>
#include <winrt/Windows.UI.Xaml.h>
#include <winrt/Windows.UI.Xaml.Hosting.h>

#include <any>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace roundly::tap {

// Compositor visual Translation property (WUC SpringVector3Animation target).
inline constexpr const wchar_t* kPropVisualTranslation = L"CompositionVisual.Translation";

struct PropertyValue {
    bool isUnset = true;
    std::any payload;

    static PropertyValue unset() {
        return PropertyValue{ true, {} };
    }

    static PropertyValue from(std::any value) {
        return PropertyValue{ false, std::move(value) };
    }
};

struct RollbackStats {
    size_t restoredValues = 0;
    size_t clearedValues = 0;
    size_t restoredVisuals = 0;
    size_t failedOps = 0;
};

class IPropertyRollbackBackend {
public:
    virtual ~IPropertyRollbackBackend() = default;

    virtual bool read_local_value(uint64_t elementHandle, const std::wstring& propKey, PropertyValue& outValue) noexcept = 0;
    virtual bool set_value(uint64_t elementHandle, const std::wstring& propKey, const PropertyValue& value) noexcept = 0;
    virtual bool clear_value(uint64_t elementHandle, const std::wstring& propKey) noexcept = 0;

    virtual bool get_child_visual(uint64_t elementHandle, std::any& outVisual) noexcept = 0;
    virtual bool set_child_visual(uint64_t elementHandle, const std::any& visual) noexcept = 0;
    virtual bool values_equal(const PropertyValue& a, const PropertyValue& b) const noexcept {
        if (a.isUnset != b.isUnset || a.payload.type() != b.payload.type()) return false;
        if (a.isUnset) return true;
        if (a.payload.type() == typeid(std::string)) {
            return std::any_cast<const std::string&>(a.payload) == std::any_cast<const std::string&>(b.payload);
        }
        if (a.payload.type() == typeid(std::wstring)) {
            return std::any_cast<const std::wstring&>(a.payload) == std::any_cast<const std::wstring&>(b.payload);
        }
        if (a.payload.type() == typeid(int)) return std::any_cast<int>(a.payload) == std::any_cast<int>(b.payload);
        if (a.payload.type() == typeid(double)) return std::any_cast<double>(a.payload) == std::any_cast<double>(b.payload);
        if (a.payload.type() == typeid(float)) return std::any_cast<float>(a.payload) == std::any_cast<float>(b.payload);
        if (a.payload.type() == typeid(uint32_t)) return std::any_cast<uint32_t>(a.payload) == std::any_cast<uint32_t>(b.payload);
        return false;
    }
    virtual bool visuals_equal(const std::any& a, const std::any& b) const noexcept {
        return a.type() == typeid(std::string) && b.type() == typeid(std::string) && a.has_value() && b.has_value() &&
            std::any_cast<const std::string&>(a) == std::any_cast<const std::string&>(b);
    }
};

// Records original ReadLocalValue / ElementChildVisual states on first modification and
// rolls everything back in reverse order on Reset or TAP Unload.
class PropertyRollbackJournal {
public:
    explicit PropertyRollbackJournal(IPropertyRollbackBackend* backend = nullptr) noexcept;

    void set_backend(IPropertyRollbackBackend* backend) noexcept;

    // Captures original ReadLocalValue on first touch, then applies newValue.
    bool set_property(uint64_t elementHandle, const std::wstring& propKey, const PropertyValue& newValue) noexcept;

    // Captures original ElementChildVisual on first touch, then applies newVisual.
    bool set_child_visual(uint64_t elementHandle, const std::any& newVisual) noexcept;

    // Drops tracked entries for a removed XAML node without touching the dead handle.
    void forget_element(uint64_t elementHandle) noexcept;

    // Rolls back all properties and child visuals tracked for a single element.
    RollbackStats rollback_element(uint64_t elementHandle) noexcept;

    // Rolls back every tracked property and child visual (LIFO) and clears the journal.
    RollbackStats rollback_all() noexcept;

    // Separate Compact Dock operation journal: toggling Compact OFF unwinds ONLY Compact properties.
    bool set_compact_property(
        uint64_t rootHandle,
        uint64_t elementHandle,
        const std::wstring& propKey,
        const PropertyValue& newValue) noexcept;
    bool has_compact_property(uint64_t elementHandle, const std::wstring& propKey) const noexcept;
    RollbackStats rollback_compact_element(uint64_t elementHandle) noexcept;
    RollbackStats rollback_compact_root(
        uint64_t rootHandle,
        const std::unordered_set<uint64_t>* skipHandles = nullptr) noexcept;
    RollbackStats rollback_compact_all() noexcept;
    void forget_compact_element(uint64_t elementHandle) noexcept;
    void forget_compact_root(uint64_t rootHandle) noexcept;
    size_t tracked_compact_property_count() const noexcept;

    size_t tracked_property_count() const noexcept;
    size_t tracked_visual_count() const noexcept;
    bool has_property(uint64_t elementHandle, const std::wstring& propKey) const noexcept;
    bool has_element(uint64_t elementHandle) const noexcept;

private:
    struct PropEntry {
        uint64_t elementHandle = 0;
        std::wstring propKey;
        PropertyValue originalValue;
        PropertyValue lastWrittenValue;
        bool ownsValue = false;
    };

    struct CompactPropEntry {
        uint64_t rootHandle = 0;
        uint64_t elementHandle = 0;
        std::wstring propKey;
        PropertyValue originalValue;
        PropertyValue lastWrittenValue;
        bool ownsValue = false;
    };

    struct VisualEntry {
        uint64_t elementHandle = 0;
        std::any originalVisual;
        std::any lastWrittenVisual;
        bool ownsVisual = false;
    };

    static std::wstring make_composite_key(uint64_t elementHandle, const std::wstring& propKey);

    mutable std::mutex m_mutex;
    IPropertyRollbackBackend* m_backend = nullptr;
    std::vector<PropEntry> m_propLog;
    std::unordered_map<std::wstring, size_t> m_propIndex;
    std::vector<CompactPropEntry> m_compactPropLog;
    std::unordered_map<std::wstring, size_t> m_compactPropIndex;
    std::vector<VisualEntry> m_visualLog;
    std::unordered_map<uint64_t, size_t> m_visualIndex;
};

// Production WinRT XAML backend using DependencyObject::ReadLocalValue / SetValue / ClearValue
// and ElementCompositionPreview::GetElementChildVisual / SetElementChildVisual.
class XamlPropertyRollbackBackend final : public IPropertyRollbackBackend {
public:
    void register_property(const std::wstring& propKey, const winrt::Windows::UI::Xaml::DependencyProperty& dp) noexcept;
    void register_element(uint64_t elementHandle, const winrt::Windows::UI::Xaml::DependencyObject& obj) noexcept;
    void unregister_element(uint64_t elementHandle) noexcept;
    void clear_elements() noexcept;

    bool read_local_value(uint64_t elementHandle, const std::wstring& propKey, PropertyValue& outValue) noexcept override;
    bool set_value(uint64_t elementHandle, const std::wstring& propKey, const PropertyValue& value) noexcept override;
    bool clear_value(uint64_t elementHandle, const std::wstring& propKey) noexcept override;

    bool get_child_visual(uint64_t elementHandle, std::any& outVisual) noexcept override;
    bool set_child_visual(uint64_t elementHandle, const std::any& visual) noexcept override;
    bool values_equal(const PropertyValue& a, const PropertyValue& b) const noexcept override;
    bool visuals_equal(const std::any& a, const std::any& b) const noexcept override;

private:
    winrt::Windows::UI::Xaml::DependencyObject find_element(uint64_t handle) const noexcept;
    winrt::Windows::UI::Xaml::DependencyProperty find_property(const std::wstring& propKey) const noexcept;

    mutable std::mutex m_mutex;
    std::unordered_map<uint64_t, winrt::Windows::UI::Xaml::DependencyObject> m_elements;
    std::unordered_map<std::wstring, winrt::Windows::UI::Xaml::DependencyProperty> m_properties;
};

} // namespace roundly::tap
