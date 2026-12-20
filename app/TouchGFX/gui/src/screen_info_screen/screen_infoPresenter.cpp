#include <gui/screen_info_screen/screen_infoView.hpp>
#include <gui/screen_info_screen/screen_infoPresenter.hpp>

screen_infoPresenter::screen_infoPresenter(screen_infoView& v)
    : view(v)
{

}

void screen_infoPresenter::activate()
{

}

void screen_infoPresenter::deactivate()
{

}

void screen_infoPresenter::update_screen()
{
#ifndef SIMULATOR
    // POT1 (adc index 0, 16-bit) scrolls the info content vertically; same pot that
    // drives the edit screen's horizontal swipe container.
    if (model->get_adc_value_ptr() != NULL)
    {
        view.set_scroll_from_pot(model->get_adc_value_ptr()[0]);
    }
#endif
	view.updatescreen();
}


void screen_infoPresenter::update_DSP(){
#ifndef SIMULATOR
    model->set_dsp_fw_update_flg();
#endif
}