// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Diffractor's agent session (-mcp) and single tool call (-tool:), served by libdesktop's agent host
// (libdesktop/ui/agent.h), which owns the session, its switches and tiers, its jobs and waits, and the tools any window
// answers. Here is what Diffractor tells the host of itself - its window, made when a tool first needs it, its
// commands and what each needs, what keeps it busy, what its window shows and offers, its dialogs and the picture
// types it saves - and its own tools: the library's, the Movie and developer's tools, the window's navigation,
// selection and task panels, its input acted out as a tutorial's steps, tutorials and recordings, and faces.
// docs/agents.md owns Diffractor's part of the session.

#pragma once

#include "libdesktop/ui/agent.h"

class app_frame;

// What the agent host asks of Diffractor.
class diffractor_agent final : public ui::agent_app
{
public:
	explicit diffractor_agent(app_frame& app) : _app(app) {}

	core::mcp::server_info agent_info() override;
	ui::frame_ptr agent_window() override;
	ui::frame_host* agent_window_host() override;
	bool make_agent_window(std::string& why) override;
	std::vector<std::pair<std::string, std::string>> agent_help() override;
	std::vector<ui::agent_command> agent_commands() override;
	void agent_run(const ui::agent_command& c) override;
	void agent_open_menu(const ui::command_ptr& c) override;
	std::vector<std::string> agent_busy() override;
	bool agent_caught_up() override;
	void agent_update() override;
	std::string agent_status(core::json::writer& json) override;
	void agent_window_status(core::json::writer& json) override;
	std::string agent_view(core::json::writer& json, size_t listed) override;
	std::vector<std::pair<std::string, std::string>> agent_facts() override;
	std::vector<std::pair<std::string, int64_t>> agent_counters() override;
	void agent_targets(ui::agent_walk& walk) override;
	bool agent_describe(const ui::element_ptr& e, ui::agent_element& description) override;
	ui::command_ptr agent_hover_command(commands id) override;
	std::vector<ui::agent_dialog> agent_dialogs() override;
	std::vector<std::string> agent_image_types() override;
	std::vector<uint8_t> agent_encode(const core::const_surface_ptr& image, std::string_view extension) override;

private:
	app_frame& _app;
};

// Diffractor's own tools, offered beside the host's. Each area's.
void add_diffractor_tools(ui::agent_host& host, app_frame& app);
void add_engine_tools(ui::agent_host& host, app_frame& app);
void add_library_tools(ui::agent_host& host, app_frame& app);
void add_ui_tools(ui::agent_host& host, app_frame& app);
void add_face_tools(ui::agent_host& host, app_frame& app);

// A command as a session runs it: its name, and what it needs beyond reading - write, network, launch, or refused -
// and why.
ui::agent_command agent_command_of(const app_frame& app, commands id);
// Whether the window has caught up with what was done: nothing waiting to be laid out or drawn, and no task's review
// still being worked out.
bool agent_window_caught_up(const app_frame& app);
// What keeps the window busy - loading, scanning, indexing, acting out steps, running a task - which the host waits
// out.
std::vector<std::string> agent_window_busy(const app_frame& app);
std::string_view agent_view_name(view_type v);
// The view, the search and the items shown, naming the first `listed` of them and of the selection: into an open
// object, and as text.
void write_agent_view(core::json::writer& json, const app_frame& app, size_t listed);
std::string agent_view_text(const app_frame& app, size_t listed);
