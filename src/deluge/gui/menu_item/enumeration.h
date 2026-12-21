#pragma once
#include "gui/menu_item/value.h"
#include <algorithm>

namespace deluge::gui::menu_item {

/**
 * @brief An enumeration has a fixed number of items, with values from 1 to n (exclusive)
 */
class Enumeration : public Value<int32_t> {
public:
	using Value::Value;
	void beginSession(MenuItem* navigatedBackwardFrom) override;
	void selectEncoderAction(int32_t offset) override;
	virtual size_t size() = 0;
	int32_t knobLayerSteps() override {
		const int32_t range = static_cast<int32_t>(size()) - 1;
		return (range > 0 && range <= 127) ? range : 0;
	}
	int32_t knobLayerValue() override {
		const int64_t count = static_cast<int64_t>(size());
		if (count <= 1) {
			return -1;
		}
		const int64_t v = std::clamp<int64_t>(getValue(), 0, count - 1);
		return static_cast<int32_t>((v * 127 + (count - 1) / 2) / (count - 1));
	}
	/// @brief  Should this menu wrap around?
	virtual bool wrapAround();
	void renderInHorizontalMenu(const SlotPosition& slot) override;

protected:
	void drawPixelsForOled() override = 0;
	void drawValue() override;
	/// Subclasses should implement this to provide a string suitable for using in a horizontal menu.
	/// Writes to a buffer instead of returning a value, since some subclasses (SyncLevel) must generate
	/// their option names. Default implementation renders the current value as number.
	virtual void getShortOption(StringBuf&);
	void getNotificationValue(StringBuf& value) override { getShortOption(value); }
};

} // namespace deluge::gui::menu_item
