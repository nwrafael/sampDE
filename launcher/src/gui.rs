use std::cell::RefCell;
use std::cmp::Ordering;
use std::path::{Path, PathBuf};
use std::rc::Rc;
use std::time::Duration;

use slint::{ComponentHandle, ModelRc, SharedString, VecModel};

use crate::config::{self, Config, SavedServer, Theme};
use crate::inject;
use crate::query::{self, PlayerInfo, QueryJob, QuerySnapshot, Rule};
use crate::ui::{Launcher, PlayerRow, RuleRow, ServerRow};

const QUERY_TIMEOUT: Duration = Duration::from_millis(900);

#[derive(Clone, Debug)]
pub(crate) struct ServerEntry {
	pub id: i32,
	pub saved: SavedServer,
	pub online: bool,
	pub querying: bool,
	pub queried_once: bool,
	pub passworded: bool,
	pub players: u16,
	pub max_players: u16,
	pub ping_ms: Option<u32>,
	pub gamemode: String,
	pub language: String,
	pub player_list: Option<Vec<PlayerInfo>>,
	pub rules: Vec<Rule>,
}

impl ServerEntry {
	fn from_saved(id: i32, saved: SavedServer) -> Self {
		Self {
			id,
			saved,
			online: false,
			querying: false,
			queried_once: false,
			passworded: false,
			players: 0,
			max_players: 0,
			ping_ms: None,
			gamemode: String::new(),
			language: String::new(),
			player_list: None,
			rules: Vec::new(),
		}
	}

	pub fn display_hostname(&self) -> String {
		if !self.saved.name.trim().is_empty() {
			return self.saved.name.clone();
		}
		if self.querying && !self.queried_once {
			return format!("(Retrieving info...) {}", self.saved.address());
		}
		self.saved.address()
	}

	fn to_row(&self, classic: bool) -> ServerRow {
		let players_text = if self.online {
			format!("{} / {}", self.players, self.max_players)
		} else if classic {
			"0 / 0".into()
		} else {
			"—".into()
		};

		let (ping_text, ping_tier) = match (self.online, self.ping_ms) {
			(true, Some(ms)) => {
				let tier = if ms < 80 { 1 } else if ms <= 180 { 2 } else { 3 };
				let text = if classic { ms.to_string() } else { format!("{ms} ms") };
				(text, tier)
			}
			_ => (if classic { "-".into() } else { "—".into() }, 0),
		};

		ServerRow {
			id: self.id,
			hostname: self.display_hostname().into(),
			address: self.saved.address().into(),
			players_text: players_text.into(),
			ping_text: ping_text.into(),
			ping_tier,
			gamemode: if self.gamemode.is_empty() && !classic { "—".into() } else { self.gamemode.clone().into() },
			language: if self.language.is_empty() && !classic { "—".into() } else { self.language.clone().into() },
			passworded: self.passworded || !self.saved.password.is_empty(),
			has_saved_password: !self.saved.password.is_empty(),
			online: self.online,
			querying: self.querying,
		}
	}
}

pub(crate) struct AppState {
	pub cfg: Config,
	pub entries: Vec<ServerEntry>,
	pub next_id: i32,
	pub selected_id: Option<i32>,
	pub filter: String,
	pub sort_col: i32,
	pub sort_asc: bool,
	pub pending_queries: usize,
	pub dirty_hostnames: bool,
	pub editing_id: Option<i32>,
	pub prompt_target_id: Option<i32>,
}

impl AppState {
	pub fn from_config(cfg: Config) -> Self {
		let mut next_id = 1i32;
		let entries: Vec<ServerEntry> = cfg
			.servers
			.iter()
			.cloned()
			.map(|s| {
				let id = next_id;
				next_id += 1;
				ServerEntry::from_saved(id, s)
			})
			.collect();
		let selected_id = entries.first().map(|e| e.id);
		Self {
			cfg,
			entries,
			next_id,
			selected_id,
			filter: String::new(),
			sort_col: 0,
			sort_asc: true,
			pending_queries: 0,
			dirty_hostnames: false,
			editing_id: None,
			prompt_target_id: None,
		}
	}

	fn persist(&mut self) {
		self.cfg.servers = self.entries.iter().map(|e| e.saved.clone()).collect();
		self.dirty_hostnames = false;
		self.cfg.save();
	}

	pub fn visible_indices(&self) -> Vec<usize> {
		let needle = self.filter.trim().to_ascii_lowercase();
		let mut indices: Vec<usize> = self
			.entries
			.iter()
			.enumerate()
			.filter(|(_, e)| {
				if needle.is_empty() {
					return true;
				}
				e.display_hostname().to_ascii_lowercase().contains(&needle)
					|| e.saved.address().to_ascii_lowercase().contains(&needle)
					|| e.gamemode.to_ascii_lowercase().contains(&needle)
					|| e.language.to_ascii_lowercase().contains(&needle)
			})
			.map(|(idx, _)| idx)
			.collect();

		if self.sort_col != 0 {
			indices.sort_by(|&a, &b| {
				let ea = &self.entries[a];
				let eb = &self.entries[b];
				let ord = match self.sort_col {
					1 => ea
						.display_hostname()
						.to_ascii_lowercase()
						.cmp(&eb.display_hostname().to_ascii_lowercase()),
					2 => match (ea.online, eb.online) {
						(true, false) => return Ordering::Less,
						(false, true) => return Ordering::Greater,
						_ => ea.players.cmp(&eb.players),
					},
					3 => match (ea.online.then_some(ea.ping_ms).flatten(), eb.online.then_some(eb.ping_ms).flatten()) {
						(Some(pa), Some(pb)) => pa.cmp(&pb),
						(Some(_), None) => return Ordering::Less,
						(None, Some(_)) => return Ordering::Greater,
						(None, None) => Ordering::Equal,
					},
					4 => ea.gamemode.to_ascii_lowercase().cmp(&eb.gamemode.to_ascii_lowercase()),
					5 => ea.language.to_ascii_lowercase().cmp(&eb.language.to_ascii_lowercase()),
					_ => Ordering::Equal,
				};
				if self.sort_asc { ord } else { ord.reverse() }
			});
		}
		indices
	}

	pub fn toggle_sort(&mut self, col: i32) {
		if self.sort_col != col {
			self.sort_col = col;
			self.sort_asc = col != 2; // Players defaults to highest-first
		} else {
			let default_asc = col != 2;
			if self.sort_asc == default_asc {
				self.sort_asc = !default_asc;
			} else {
				self.sort_col = 0;
				self.sort_asc = true;
			}
		}
	}

	pub fn apply_snapshot(&mut self, id: i32, include_details: bool, res: Result<QuerySnapshot, String>) {
		let Some(entry) = self.entries.iter_mut().find(|e| e.id == id) else { return };
		entry.querying = false;
		entry.queried_once = true;
		match res {
			Ok(snap) => {
				entry.online = true;
				entry.passworded = snap.info.passworded;
				entry.players = snap.info.players;
				entry.max_players = snap.info.max_players;
				entry.ping_ms = Some(snap.ping_ms);
				entry.gamemode = snap.info.gamemode;
				entry.language = snap.info.language;
				let host_title = snap.info.hostname.trim();
				if !host_title.is_empty() && entry.saved.name != host_title {
					entry.saved.name = host_title.to_owned();
					self.dirty_hostnames = true;
				}
				if include_details {
					entry.player_list = snap.players;
					entry.rules = snap.rules;
				}
			}
			Err(_) => {
				entry.online = false;
				entry.ping_ms = None;
			}
		}
	}
}

fn game_validation(raw: &str) -> (bool, String) {
	let trimmed = raw.trim();
	if trimmed.is_empty() {
		return (false, "Select the folder containing Gameface\\Binaries\\Win64\\SanAndreas.exe".into());
	}
	let exe = config::game_exe_path(Path::new(trimmed));
	if exe.is_file() {
		(true, format!("Found {}", exe.display()))
	} else {
		(false, format!("SanAndreas.exe not found at {}", exe.display()))
	}
}

fn set_status(ui: &Launcher, text: impl Into<SharedString>, is_error: bool) {
	ui.set_status_text(text.into());
	ui.set_status_is_error(is_error);
}

pub(crate) fn sync_ui(ui: &Launcher, state: &mut AppState) {
	let classic = state.cfg.theme == Theme::Classic;
	if ui.get_classic() != classic {
		ui.set_classic(classic);
	}

	let visible = state.visible_indices();
	if let Some(sel) = state.selected_id {
		if !state.entries.iter().any(|e| e.id == sel) {
			state.selected_id = visible.first().map(|&idx| state.entries[idx].id);
		}
	} else if let Some(&idx) = visible.first() {
		state.selected_id = Some(state.entries[idx].id);
	}

	let rows: Vec<ServerRow> = visible.iter().map(|&idx| state.entries[idx].to_row(classic)).collect();
	ui.set_servers(ModelRc::new(VecModel::from(rows)));
	ui.set_total_servers(state.entries.len() as i32);

	let total_players: i32 = state.entries.iter().filter(|e| e.online).map(|e| e.players as i32).sum();
	ui.set_total_players(total_players);
	ui.set_sort_col(state.sort_col);
	ui.set_sort_asc(state.sort_asc);
	ui.set_refreshing(state.pending_queries > 0);

	let (game_ok, game_hint) = game_validation(&state.cfg.game);
	ui.set_game_valid(game_ok);
	ui.set_settings_game_valid(game_ok);
	ui.set_settings_game_hint(game_hint.into());

	let selected_entry = state.selected_id.and_then(|id| state.entries.iter().find(|e| e.id == id));
	if let Some(entry) = selected_entry {
		let row = entry.to_row(classic);
		ui.set_selected_id(entry.id);
		ui.set_has_selection(true);
		ui.set_sel_hostname(row.hostname);
		ui.set_sel_address(row.address);
		ui.set_sel_players(row.players_text);
		ui.set_sel_ping(row.ping_text);
		ui.set_sel_ping_tier(row.ping_tier);
		ui.set_sel_gamemode(entry.gamemode.clone().into());
		ui.set_sel_language(entry.language.clone().into());
		ui.set_sel_passworded(entry.passworded || !entry.saved.password.is_empty());
		ui.set_sel_has_saved_password(!entry.saved.password.is_empty());
		ui.set_sel_online(entry.online);

		let player_rows: Vec<PlayerRow> = entry
			.player_list
			.as_deref()
			.unwrap_or(&[])
			.iter()
			.map(|p| PlayerRow { name: p.name.clone().into(), score: p.score.to_string().into() })
			.collect();
		let players_hint = if entry.querying && !entry.queried_once {
			"Querying server...".to_owned()
		} else if !entry.online {
			if entry.queried_once { "Server did not respond".into() } else { "Waiting for query...".into() }
		} else if entry.players == 0 {
			"No players online".into()
		} else if entry.player_list.is_none() && entry.players > 100 {
			format!("{} players online (list omitted over 100)", entry.players)
		} else {
			"No players online".into()
		};
		ui.set_sel_player_rows(ModelRc::new(VecModel::from(player_rows)));
		ui.set_sel_players_empty_hint(players_hint.into());

		let rule_rows: Vec<RuleRow> = entry
			.rules
			.iter()
			.map(|r| RuleRow { name: r.name.clone().into(), value: r.value.clone().into() })
			.collect();
		let rules_hint = if entry.querying && !entry.queried_once {
			"Querying rules..."
		} else if !entry.online {
			if entry.queried_once { "Server did not respond" } else { "Waiting for query..." }
		} else {
			"No rules reported"
		};
		ui.set_sel_rule_rows(ModelRc::new(VecModel::from(rule_rows)));
		ui.set_sel_rules_empty_hint(rules_hint.into());
	} else {
		ui.set_selected_id(-1);
		ui.set_has_selection(false);
		ui.set_sel_player_rows(ModelRc::new(VecModel::default()));
		ui.set_sel_rule_rows(ModelRc::new(VecModel::default()));
	}
}

fn dispatch_queries(ui: &Launcher, state: &Rc<RefCell<AppState>>, targets: Vec<(i32, bool)>) {
	let mut jobs = Vec::with_capacity(targets.len());
	{
		let mut st = state.borrow_mut();
		for (id, include_details) in targets {
			if let Some(entry) = st.entries.iter_mut().find(|e| e.id == id) {
				entry.querying = true;
				jobs.push((
					include_details,
					QueryJob {
						id: id as u64,
						host: entry.saved.host.clone(),
						port: entry.saved.port,
						include_details,
					},
				));
				st.pending_queries += 1;
			}
		}
		sync_ui(ui, &mut st);
	}
	if jobs.is_empty() {
		return;
	}

	let detail_flags: std::sync::Arc<Vec<(u64, bool)>> =
		std::sync::Arc::new(jobs.iter().map(|(det, j)| (j.id, *det)).collect());
	let raw_jobs: Vec<QueryJob> = jobs.into_iter().map(|(_, j)| j).collect();
	let weak = ui.as_weak();

	// Capture thread-local state safely via event loop wakeup
	let state_ptr = SharedStateHandle::new(state);
	query::spawn_queries(raw_jobs, QUERY_TIMEOUT, move |job_id, res| {
		let include_details = detail_flags.iter().find(|(id, _)| *id == job_id).is_some_and(|(_, d)| *d);
		let weak = weak.clone();
		let handle = state_ptr.clone();
		let _ = slint::invoke_from_event_loop(move || {
			let Some(ui) = weak.upgrade() else { return };
			handle.with(|st| {
				st.pending_queries = st.pending_queries.saturating_sub(1);
				st.apply_snapshot(job_id as i32, include_details, res);
				if st.pending_queries == 0 && st.dirty_hostnames {
					st.persist();
				}
				sync_ui(&ui, st);
			});
		});
	});
}

/// Keeps `Rc<RefCell<AppState>>` strictly on the Slint UI thread while allowing worker threads to schedule callbacks.
struct UiThreadCell(Rc<RefCell<AppState>>);
// SAFETY: `UiThreadCell` is constructed on the UI thread, never dereferenced outside `slint::invoke_from_event_loop`
// closures (which execute exclusively on the UI thread), and dropped on the UI thread or without touching inner data.
unsafe impl Send for UiThreadCell {}
unsafe impl Sync for UiThreadCell {}

#[derive(Clone)]
struct SharedStateHandle(std::sync::Arc<UiThreadCell>);

impl SharedStateHandle {
	fn new(rc: &Rc<RefCell<AppState>>) -> Self {
		Self(std::sync::Arc::new(UiThreadCell(Rc::clone(rc))))
	}

	fn with<F: FnOnce(&mut AppState)>(&self, f: F) {
		if let Ok(mut guard) = self.0.0.try_borrow_mut() {
			f(&mut guard);
		}
	}
}

fn refresh_all_servers(ui: &Launcher, state: &Rc<RefCell<AppState>>, announce: bool) {
	let (targets, count) = {
		let st = state.borrow();
		let sel = st.selected_id;
		let list: Vec<(i32, bool)> = st.entries.iter().map(|e| (e.id, Some(e.id) == sel)).collect();
		let n = list.len();
		(list, n)
	};
	if count == 0 {
		return;
	}
	if announce {
		set_status(ui, format!("Refreshing {count} server{}...", if count == 1 { "" } else { "s" }), false);
	}
	dispatch_queries(ui, state, targets);
}

fn launch_with_password(ui: &Launcher, st: &mut AppState, id: i32, password_override: Option<String>) {
	let nick = match config::validate_nick(ui.get_nick().as_str()) {
		Ok(n) => n,
		Err(msg) => {
			set_status(ui, msg, true);
			return;
		}
	};
	st.cfg.nick = nick.clone();
	st.persist();

	let Some(entry) = st.entries.iter().find(|e| e.id == id).cloned() else {
		set_status(ui, "Select a server before connecting", true);
		return;
	};

	let password = password_override.or_else(|| (!entry.saved.password.is_empty()).then(|| entry.saved.password.clone()));
	let args = crate::Args {
		nick,
		host: entry.saved.host,
		port: entry.saved.port,
		password,
		game: PathBuf::from(st.cfg.game.trim()),
		game_args: Vec::new(),
	};

	match crate::start(&args) {
		Ok(()) => set_status(ui, format!("Launched GTA: San Andreas – DE ({}:{})", args.host, args.port), false),
		Err(e) => set_status(ui, e, true),
	}
}

fn initiate_connect(ui: &Launcher, state: &Rc<RefCell<AppState>>, target_id: Option<i32>) {
	let mut st = state.borrow_mut();
	if let Some(id) = target_id {
		st.selected_id = Some(id);
	}

	let nick = match config::validate_nick(ui.get_nick().as_str()) {
		Ok(n) => n,
		Err(msg) => {
			sync_ui(ui, &mut st);
			set_status(ui, msg, true);
			return;
		}
	};
	st.cfg.nick = nick;

	let Some(id) = st.selected_id else {
		set_status(ui, "Add and select a server first", true);
		return;
	};

	if st.cfg.game.trim().is_empty() {
		ui.set_settings_game_path(st.cfg.game.clone().into());
		sync_ui(ui, &mut st);
		ui.set_modal_kind(4);
		set_status(ui, "Select your GTA: San Andreas – DE folder in Settings before connecting", true);
		return;
	}

	let exe = config::game_exe_path(Path::new(st.cfg.game.trim()));
	if !exe.is_file() {
		ui.set_settings_game_path(st.cfg.game.clone().into());
		sync_ui(ui, &mut st);
		ui.set_modal_kind(4);
		set_status(ui, format!("SanAndreas.exe not found at {}", exe.display()), true);
		return;
	}

	let prompt_info = st.entries.iter().find(|e| e.id == id).and_then(|e| {
		(e.passworded && e.saved.password.is_empty()).then(|| (e.display_hostname(), e.saved.address()))
	});
	if let Some((title, addr)) = prompt_info {
		st.prompt_target_id = Some(id);
		ui.set_prompt_server_title(title.into());
		ui.set_prompt_server_address(addr.into());
		ui.set_prompt_password(SharedString::default());
		ui.set_prompt_save_password(true);
		ui.set_modal_error(SharedString::default());
		sync_ui(ui, &mut st);
		ui.set_modal_kind(3);
		return;
	}

	launch_with_password(ui, &mut st, id, None);
	sync_ui(ui, &mut st);
}

pub fn run() -> Result<(), String> {
	let ui = Launcher::new().map_err(|e| e.to_string())?;
	let cfg = Config::load();
	ui.set_nick(cfg.nick.clone().into());
	ui.set_classic(cfg.theme == Theme::Classic);
	ui.set_can_browse_folder(cfg!(windows));

	let state = Rc::new(RefCell::new(AppState::from_config(cfg)));
	{
		let mut st = state.borrow_mut();
		sync_ui(&ui, &mut st);
	}

	// Nickname edits
	{
		let state = Rc::clone(&state);
		ui.on_nick_edited(move |val| {
			let mut st = state.borrow_mut();
			st.cfg.nick = val.trim().to_owned();
			st.persist();
		});
	}

	// Filter & clear filter
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		ui.on_filter_edited(move |val| {
			let Some(ui) = weak.upgrade() else { return };
			let mut st = state.borrow_mut();
			st.filter = val.to_string();
			sync_ui(&ui, &mut st);
		});
	}
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		ui.on_clear_filter(move || {
			let Some(ui) = weak.upgrade() else { return };
			ui.set_filter_text(SharedString::default());
			let mut st = state.borrow_mut();
			st.filter.clear();
			sync_ui(&ui, &mut st);
		});
	}

	// Column sorting
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		ui.on_toggle_sort(move |col| {
			let Some(ui) = weak.upgrade() else { return };
			let mut st = state.borrow_mut();
			st.toggle_sort(col);
			sync_ui(&ui, &mut st);
		});
	}

	// Select server (queries details for newly selected row)
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		ui.on_select_server(move |id| {
			let Some(ui) = weak.upgrade() else { return };
			{
				let mut st = state.borrow_mut();
				st.selected_id = Some(id);
				sync_ui(&ui, &mut st);
			}
			dispatch_queries(&ui, &state, vec![(id, true)]);
		});
	}

	// Connect (button or double-click)
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		ui.on_connect_selected(move || {
			let Some(ui) = weak.upgrade() else { return };
			initiate_connect(&ui, &state, None);
		});
	}
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		ui.on_connect_server(move |id| {
			let Some(ui) = weak.upgrade() else { return };
			initiate_connect(&ui, &state, Some(id));
		});
	}

	// Refresh all
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		ui.on_refresh_all(move || {
			let Some(ui) = weak.upgrade() else { return };
			refresh_all_servers(&ui, &state, true);
		});
	}

	// Add / Edit / Remove Server
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		ui.on_open_add_server(move || {
			let Some(ui) = weak.upgrade() else { return };
			state.borrow_mut().editing_id = None;
			ui.set_server_input_address(SharedString::default());
			ui.set_server_input_password(SharedString::default());
			ui.set_server_show_password(false);
			ui.set_modal_error(SharedString::default());
			ui.set_modal_kind(1);
		});
	}
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		ui.on_open_edit_server(move || {
			let Some(ui) = weak.upgrade() else { return };
			let mut st = state.borrow_mut();
			let Some(id) = st.selected_id else { return };
			let Some(entry) = st.entries.iter().find(|e| e.id == id).cloned() else { return };
			st.editing_id = Some(id);
			ui.set_server_input_address(entry.saved.address().into());
			ui.set_server_input_password(entry.saved.password.into());
			ui.set_server_show_password(false);
			ui.set_modal_error(SharedString::default());
			ui.set_modal_kind(2);
		});
	}
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		ui.on_submit_server_modal(move || {
			let Some(ui) = weak.upgrade() else { return };
			let addr_raw = ui.get_server_input_address().to_string();
			let pass_raw = ui.get_server_input_password().to_string();
			let (host, port) = match config::parse_address(&addr_raw) {
				Ok(hp) => hp,
				Err(err) => {
					ui.set_modal_error(err.into());
					return;
				}
			};

			let mut query_target: Option<i32> = None;
			{
				let mut st = state.borrow_mut();
				if let Some(edit_id) = st.editing_id {
					if st.entries.iter().any(|e| {
						e.id != edit_id && e.saved.host.eq_ignore_ascii_case(&host) && e.saved.port == port
					}) {
						ui.set_modal_error("That server is already in your favourites.".into());
						return;
					}
					if let Some(entry) = st.entries.iter_mut().find(|e| e.id == edit_id) {
						let addr_changed = !entry.saved.host.eq_ignore_ascii_case(&host) || entry.saved.port != port;
						entry.saved.host = host.clone();
						entry.saved.port = port;
						entry.saved.password = pass_raw;
						if addr_changed {
							entry.saved.name.clear();
							entry.online = false;
							entry.queried_once = false;
							entry.player_list = None;
							entry.rules.clear();
							query_target = Some(edit_id);
						}
					}
					st.editing_id = None;
					st.persist();
					sync_ui(&ui, &mut st);
					set_status(&ui, format!("Updated {host}:{port}"), false);
				} else if let Some(existing) = st
					.entries
					.iter_mut()
					.find(|e| e.saved.host.eq_ignore_ascii_case(&host) && e.saved.port == port)
				{
					if !pass_raw.is_empty() {
						existing.saved.password = pass_raw;
					}
					let id = existing.id;
					st.selected_id = Some(id);
					st.persist();
					sync_ui(&ui, &mut st);
					query_target = Some(id);
					set_status(&ui, format!("Selected existing server {host}:{port}"), false);
				} else {
					let id = st.next_id;
					st.next_id += 1;
					st.entries.push(ServerEntry::from_saved(
						id,
						SavedServer { host: host.clone(), port, name: String::new(), password: pass_raw },
					));
					st.selected_id = Some(id);
					st.persist();
					sync_ui(&ui, &mut st);
					query_target = Some(id);
					set_status(&ui, format!("Added {host}:{port}"), false);
				}
			}

			ui.set_modal_kind(0);
			if let Some(id) = query_target {
				dispatch_queries(&ui, &state, vec![(id, true)]);
			}
		});
	}
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		ui.on_remove_selected(move || {
			let Some(ui) = weak.upgrade() else { return };
			let next_query = {
				let mut st = state.borrow_mut();
				let Some(sel_id) = st.selected_id else { return };
				let Some(pos) = st.entries.iter().position(|e| e.id == sel_id) else { return };
				let removed = st.entries.remove(pos);
				st.selected_id = if st.entries.is_empty() {
					None
				} else {
					Some(st.entries[pos.min(st.entries.len() - 1)].id)
				};
				st.persist();
				sync_ui(&ui, &mut st);
				set_status(&ui, format!("Removed {}", removed.saved.address()), false);
				st.selected_id
			};
			if let Some(id) = next_query {
				dispatch_queries(&ui, &state, vec![(id, true)]);
			}
		});
	}

	// Server password prompt submit
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		ui.on_submit_password_prompt(move || {
			let Some(ui) = weak.upgrade() else { return };
			let pw = ui.get_prompt_password().to_string();
			if pw.is_empty() {
				ui.set_modal_error("Enter the server password.".into());
				return;
			}
			let remember = ui.get_prompt_save_password();
			let mut st = state.borrow_mut();
			let Some(target_id) = st.prompt_target_id.take() else {
				ui.set_modal_kind(0);
				return;
			};
			if remember {
				if let Some(entry) = st.entries.iter_mut().find(|e| e.id == target_id) {
					entry.saved.password = pw.clone();
				}
				st.persist();
			}
			ui.set_modal_kind(0);
			launch_with_password(&ui, &mut st, target_id, Some(pw));
			sync_ui(&ui, &mut st);
		});
	}

	// Settings modal
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		ui.on_open_settings(move || {
			let Some(ui) = weak.upgrade() else { return };
			let mut st = state.borrow_mut();
			ui.set_settings_game_path(st.cfg.game.clone().into());
			sync_ui(&ui, &mut st);
			ui.set_modal_kind(4);
		});
	}
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		ui.on_settings_game_edited(move |val| {
			let Some(ui) = weak.upgrade() else { return };
			let mut st = state.borrow_mut();
			st.cfg.game = val.trim().to_owned();
			st.persist();
			sync_ui(&ui, &mut st);
		});
	}
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		ui.on_browse_game_folder(move || {
			let Some(ui) = weak.upgrade() else { return };
			if let Some(picked) = inject::pick_folder() {
				let path_str = picked.to_string_lossy().into_owned();
				ui.set_settings_game_path(path_str.clone().into());
				let mut st = state.borrow_mut();
				st.cfg.game = path_str;
				st.persist();
				sync_ui(&ui, &mut st);
			}
		});
	}
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		ui.on_select_theme(move |classic| {
			let Some(ui) = weak.upgrade() else { return };
			let mut st = state.borrow_mut();
			st.cfg.theme = if classic { Theme::Classic } else { Theme::Modern };
			st.persist();
			sync_ui(&ui, &mut st);
		});
	}
	{
		let weak = ui.as_weak();
		ui.on_close_modal(move || {
			if let Some(ui) = weak.upgrade() {
				ui.set_modal_kind(0);
			}
		});
	}

	// Kick off initial async query batch for saved favourites
	refresh_all_servers(&ui, &state, false);

	ui.run().map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
	use super::*;
	use crate::query::ServerInfo;

	#[test]
	fn filters_sorts_and_updates_server_entries() {
		let cfg = Config {
			nick: "CJ".into(),
			game: String::new(),
			theme: Theme::Modern,
			servers: vec![
				SavedServer { host: "127.0.0.1".into(), port: 7777, name: "Grove RP".into(), password: String::new() },
				SavedServer { host: "10.0.0.2".into(), port: 7778, name: "Las Venturas Drift".into(), password: String::new() },
			],
		};
		let mut st = AppState::from_config(cfg);
		st.apply_snapshot(
			1,
			true,
			Ok(QuerySnapshot {
				info: ServerInfo {
					passworded: true,
					players: 18,
					max_players: 100,
					hostname: "Grove Street Roleplay".into(),
					gamemode: "Roleplay".into(),
					language: "PT-BR".into(),
				},
				ping_ms: 42,
				players: Some(vec![PlayerInfo { name: "Sweet".into(), score: 100 }]),
				rules: vec![Rule { name: "lagcomp".into(), value: "On".into() }],
			}),
		);
		st.apply_snapshot(
			2,
			false,
			Ok(QuerySnapshot {
				info: ServerInfo {
					passworded: false,
					players: 64,
					max_players: 200,
					hostname: "Las Venturas Drift".into(),
					gamemode: "Drift".into(),
					language: "EN".into(),
				},
				ping_ms: 15,
				players: None,
				rules: Vec::new(),
			}),
		);

		assert!(st.dirty_hostnames);
		assert_eq!(st.entries[0].saved.name, "Grove Street Roleplay");

		// Sort by players (first click = descending: 64 before 18)
		st.toggle_sort(2);
		assert_eq!(st.visible_indices(), vec![1, 0]);

		// Sort by ping (first click = ascending: 15ms before 42ms)
		st.toggle_sort(3);
		assert_eq!(st.visible_indices(), vec![1, 0]);

		// Filter by language
		st.sort_col = 0;
		st.filter = "pt-br".into();
		assert_eq!(st.visible_indices(), vec![0]);
	}
}
