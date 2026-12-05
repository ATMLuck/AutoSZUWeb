#include "app_ui.h"
#include <cstdlib>
#include <fstream>

AppUI::Button AppUI::ShowMessage(const std::string& text, const std::string& title, bool)
{
    std::ofstream(std::getenv("AUTOSZUWEB_FIXTURE_NOTICE_LOG"), std::ios::app)
        << title << '\n' << text << '\n';
    return Button::Ok;
}

bool AppUI::ShouldShowAuthenticationResult() { return false; }
