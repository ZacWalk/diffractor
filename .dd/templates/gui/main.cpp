#include "libdesktop/ui.h"
#include "libdesktop/ui/compose.h"
#include "libdesktop/ui/shell.h"

namespace
{
    // The whole application: one window whose content is composed from libdesktop's elements and controls.
    class app final : public ui::shell
    {
    public:
        app() : shell({.title = "@NAME@", .client_size = {640, 420}}) {}

        // -mcp serves the window to an agent, and -tool: calls one of its tools (libdesktop's docs/agent.md).
        bool parse_command_line(const std::string_view command_line) override { return serve_agent(command_line); }

        ui::element_ptr make_content() override
        {
            return ui::column({.gap = 12, .padding = 16},
                              ui::heading("@NAME@"),
                              ui::text("Compose the interface in make_content, from libdesktop/ui/compose.h."),
                              ui::checkbox("A check box", true),
                              ui::row({.justify = ui::flex_justify::end, .gap = 8},
                                      ui::push_button("Close", [this] { quit(0); }, ui::button_role::primary)));
        }
    };
}

int main(int argc, char** argv)
{
    return ui::run<app>("@NAME@", argc, argv);
}