#include <gui/screen_info_screen/screen_infoView.hpp>

screen_infoView::screen_infoView()
{

}

void screen_infoView::setupScreen()
{
    screen_infoViewBase::setupScreen();
    scrollableDeugInfo.setScrollDurationSlowdown(500);
    scrollableDeugInfo.setScrollDurationSpeedup(1);
}

void screen_infoView::tearDownScreen()
{
    screen_infoViewBase::tearDownScreen();
}


 void screen_infoView::btn_DSP_fw_update_pressed(){
    presenter->update_DSP();
 }
void screen_infoView::updatescreen()
{
	scrollableDeugInfo.invalidate();
}

// Vertical counterpart of screen_editView::set_scroll_from_pot: POT1 (PA6 = ADC_CHANNEL_3,
// adc_values_au32[0], 16-bit) scrolls the debug-info content up/down inside scrollableDeugInfo.
// getContainedArea() = children union expanded over the window, so its height is the content
// height independent of the current scroll offset.
void screen_infoView::set_scroll_from_pot(uint32_t pot)
{
    if (pot > 65535u)
    {
        pot = 65535u;
    }
    const Rect contained = scrollableDeugInfo.getContainedArea();
    int32_t maxBottom = (int32_t)contained.height - (int32_t)scrollableDeugInfo.getHeight();
    if (maxBottom <= 0)
    {
        return; // content fits in the window - nothing to scroll
    }
    // pot = 65535 (full CW) -> targetY = 0 (top); pot = 0 (full CCW) -> targetY = -maxBottom (bottom)
    int16_t targetY = -(int16_t)(((uint32_t)maxBottom * (65535u - pot) + 32767u) / 65535u);
    int16_t delta = (int16_t)(targetY - contained.y);
    if (delta != 0)
    {
        // doScroll clamps to the top/bottom limits internally
        scrollableDeugInfo.doScroll(0, delta);
    }
}

