use std::cell::RefCell;
use std::cmp::Ordering;
use std::path::{Path, PathBuf};
use std::rc::Rc;
use std::time::Duration;

use slint::{ComponentHandle, Model, ModelRc, SharedString, VecModel};

use crate::config::{self, Config, SavedServer, Theme};
use crate::inject;
use crate::master;
use crate::query::{self, PlayerInfo, QueryJob, QuerySnapshot, Rule};
use crate::ui::{App, Launcher, PlayerRow, RuleRow, ServerRow};

const QUERY_TIMEOUT: Duration = Duration::from_millis(900);
const PING_HISTORY: usize = 100;
// The browser re-queries the selected server this often, like samp.exe.
const SELECTED_REFRESH: Duration = Duration::from_secs(2);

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
	pub ping_history: Vec<u32>,
	/// Saved in the favourites; otherwise it came from the internet list.
	pub favorite: bool,
	/// Marked as a partner in the internet list (the Hosted tab).
	pub partner: bool,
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
			ping_history: Vec::new(),
			favorite: true,
			partner: false,
		}
	}

	pub fn display_hostname(&self) -> String {
		if !self.saved.name.trim().is_empty() {
			return self.saved.name.clone();
		}
		// Like samp.exe: a server that never answered keeps this placeholder.
		format!("(Retrieving info...) {}", self.saved.address())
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
			hostname: if classic || !self.saved.name.trim().is_empty() {
				self.display_hostname().into()
			} else {
				self.saved.address().into()
			},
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
	pub filter_mode: String,
	pub filter_language: String,
	pub sort_col: i32,
	pub sort_asc: bool,
	pub pending_queries: usize,
	pub dirty_hostnames: bool,
	pub editing_id: Option<i32>,
	/// 0 favourites, 1 internet, 2 hosted (partners).
	pub tab: i32,
	pub master_loading: bool,
	pub master_loaded: bool,
	pub filter_not_full: bool,
	pub filter_not_empty: bool,
	pub filter_no_password: bool,
	rows_model: Rc<VecModel<ServerRow>>,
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
			tab: 0,
			master_loading: false,
			master_loaded: false,
			filter_not_full: false,
			filter_not_empty: false,
			filter_no_password: false,
			rows_model: Rc::new(VecModel::default()),
			filter_mode: String::new(),
			filter_language: String::new(),
			sort_col: 0,
			sort_asc: true,
			pending_queries: 0,
			dirty_hostnames: false,
			editing_id: None,
			prompt_target_id: None,
		}
	}

	fn persist(&mut self) {
		self.cfg.servers = self.entries.iter().filter(|e| e.favorite).map(|e| e.saved.clone()).collect();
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
				let in_tab = match self.tab {
					0 => e.favorite,
					1 => !e.favorite,
					_ => !e.favorite && e.partner,
				};
				if !in_tab {
					return false;
				}
				if self.tab != 0
					&& ((self.filter_not_full && e.max_players > 0 && e.players >= e.max_players)
						|| (self.filter_not_empty && e.players == 0)
						|| (self.filter_no_password && e.passworded))
				{
					return false;
				}
				let has = |field: &str, want: &str| want.is_empty() || field.to_ascii_lowercase().contains(&want.to_ascii_lowercase());
				if !has(&e.gamemode, self.filter_mode.trim()) || !has(&e.language, self.filter_language.trim()) {
					return false;
				}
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
				if entry.ping_history.len() == PING_HISTORY {
					entry.ping_history.remove(0);
				}
				entry.ping_history.push(snap.ping_ms);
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
	ui.global::<App>().set_status_text(text.into());
	ui.global::<App>().set_status_is_error(is_error);
}

pub(crate) fn sync_ui(ui: &Launcher, state: &mut AppState) {
	let classic = state.cfg.theme == Theme::Classic;
	if ui.global::<App>().get_classic() != classic {
		ui.global::<App>().set_classic(classic);
	}

	let visible = state.visible_indices();
	if !state.selected_id.is_some_and(|sel| visible.iter().any(|&idx| state.entries[idx].id == sel)) {
		state.selected_id = visible.first().map(|&idx| state.entries[idx].id);
	}

	let rows: Vec<ServerRow> = visible.iter().map(|&idx| state.entries[idx].to_row(classic)).collect();
	let selected_row = state.selected_id.and_then(|id| rows.iter().position(|r| r.id == id));
	ui.global::<App>().set_selected_row(selected_row.map_or(-1, |i| i as i32));
	// Update rows in place: the internet list has over a thousand of them and results arrive one by one.
	let model = Rc::clone(&state.rows_model);
	if model.row_count() == rows.len() {
		for (i, row) in rows.into_iter().enumerate() {
			if model.row_data(i).as_ref() != Some(&row) {
				model.set_row_data(i, row);
			}
		}
	} else {
		model.set_vec(rows);
	}
	ui.global::<App>().set_servers(ModelRc::from(model));
	ui.global::<App>().set_total_servers(visible.len() as i32);
	ui.global::<App>().set_tab(state.tab);
	ui.global::<App>().set_master_loading(state.master_loading);

	let shown = || visible.iter().map(|&idx| &state.entries[idx]).filter(|e| e.online);
	let total_players: i32 = shown().map(|e| e.players as i32).sum();
	let total_slots: i32 = shown().map(|e| e.max_players.saturating_sub(e.players) as i32).sum();
	ui.global::<App>().set_total_players(total_players);
	ui.global::<App>().set_total_slots(total_slots);
	ui.global::<App>().set_sort_col(state.sort_col);
	ui.global::<App>().set_sort_asc(state.sort_asc);
	ui.global::<App>().set_refreshing(state.pending_queries > 0);

	let (game_ok, game_hint) = game_validation(&state.cfg.game);
	ui.global::<App>().set_game_valid(game_ok);
	ui.global::<App>().set_settings_game_valid(game_ok);
	ui.global::<App>().set_settings_game_hint(game_hint.into());

	let selected_entry = state.selected_id.and_then(|id| state.entries.iter().find(|e| e.id == id));
	if let Some(entry) = selected_entry {
		let row = entry.to_row(classic);
		ui.global::<App>().set_selected_id(entry.id);
		ui.global::<App>().set_has_selection(true);
		ui.global::<App>().set_sel_hostname(row.hostname);
		ui.global::<App>().set_sel_address(row.address);
		ui.global::<App>().set_sel_players(row.players_text);
		ui.global::<App>().set_sel_ping(row.ping_text);
		ui.global::<App>().set_sel_ping_tier(row.ping_tier);
		ui.global::<App>().set_sel_gamemode(entry.gamemode.clone().into());
		ui.global::<App>().set_sel_language(entry.language.clone().into());
		ui.global::<App>().set_sel_passworded(entry.passworded || !entry.saved.password.is_empty());
		ui.global::<App>().set_sel_has_saved_password(!entry.saved.password.is_empty());
		ui.global::<App>().set_sel_online(entry.online);
		ui.global::<App>().set_selected_is_favorite(entry.favorite);
		let weburl = entry.rules.iter().find(|r| r.name.eq_ignore_ascii_case("weburl")).map(|r| r.value.clone());
		ui.global::<App>().set_sel_weburl(weburl.unwrap_or_default().into());
		let (path, axis) = ping_path(&entry.ping_history);
		ui.global::<App>().set_sel_ping_path(path.into());
		ui.global::<App>().set_sel_ping_max(axis as i32);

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
		ui.global::<App>().set_sel_player_rows(ModelRc::new(VecModel::from(player_rows)));
		ui.global::<App>().set_sel_players_empty_hint(players_hint.into());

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
		ui.global::<App>().set_sel_rule_rows(ModelRc::new(VecModel::from(rule_rows)));
		ui.global::<App>().set_sel_rules_empty_hint(rules_hint.into());
	} else {
		ui.global::<App>().set_selected_id(-1);
		ui.global::<App>().set_has_selection(false);
		ui.global::<App>().set_sel_player_rows(ModelRc::new(VecModel::default()));
		ui.global::<App>().set_sel_rule_rows(ModelRc::new(VecModel::default()));
		ui.global::<App>().set_sel_weburl(SharedString::default());
		ui.global::<App>().set_sel_ping_path(SharedString::default());
		ui.global::<App>().set_sel_ping_max(10);
	}
}

/// Ping history as path commands in a 1000x1000 box (one slot per sample) and the chart's axis maximum.
fn ping_path(history: &[u32]) -> (String, u32) {
	let peak = history.iter().copied().max().unwrap_or(0);
	let axis = if peak <= 10 { 10 } else { peak.div_ceil(10) * 10 };
	let mut path = String::new();
	for (i, ping) in history.iter().enumerate() {
		let x = i as f32 * 1000.0 / (PING_HISTORY - 1) as f32;
		let y = 1000.0 - *ping as f32 * 1000.0 / axis as f32;
		path.push_str(&format!("{} {x:.1} {y:.1} ", if i == 0 { 'M' } else { 'L' }));
	}
	if history.len() == 1 {
		path.push_str(&format!("L 1 {:.1}", 1000.0 - peak as f32 * 1000.0 / axis as f32));
	}
	(path, axis)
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

	query::spawn_queries(raw_jobs, QUERY_TIMEOUT, move |job_id, res| {
		let include_details = detail_flags.iter().find(|(id, _)| *id == job_id).is_some_and(|(_, d)| *d);
		let weak = weak.clone();
		let _ = slint::invoke_from_event_loop(move || {
			let Some(ui) = weak.upgrade() else { return };
			with_state(|st| {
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

thread_local! {
	// The UI thread's state; query results reach it through invoke_from_event_loop.
	static UI_STATE: RefCell<Option<Rc<RefCell<AppState>>>> = const { RefCell::new(None) };
}

fn with_state(f: impl FnOnce(&mut AppState)) {
	UI_STATE.with(|s| {
		if let Some(rc) = s.borrow().as_ref() {
			if let Ok(mut st) = rc.try_borrow_mut() {
				f(&mut st);
			}
		}
	});
}

fn refresh_all_servers(ui: &Launcher, state: &Rc<RefCell<AppState>>, announce: bool) {
	if state.borrow().tab != 0 {
		master_update(ui, state);
		return;
	}
	let (targets, count) = {
		let st = state.borrow();
		let sel = st.selected_id;
		let list: Vec<(i32, bool)> =
			st.entries.iter().filter(|e| e.favorite).map(|e| (e.id, Some(e.id) == sel)).collect();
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

/// Downloads the internet list (sa-mp.mp/servers) and replaces the non-favourite entries.
fn master_update(ui: &Launcher, state: &Rc<RefCell<AppState>>) {
	{
		let mut st = state.borrow_mut();
		if st.master_loading {
			return;
		}
		st.master_loading = true;
		sync_ui(ui, &mut st);
	}
	set_status(ui, "Downloading the server list...", false);
	let weak = ui.as_weak();
	std::thread::spawn(move || {
		let result = master::fetch();
		let _ = slint::invoke_from_event_loop(move || {
			let Some(ui) = weak.upgrade() else { return };
			with_state(|st| {
				st.master_loading = false;
				match result {
					Ok(list) => {
						st.master_loaded = true;
						st.entries.retain(|e| e.favorite);
						for srv in list {
							let id = st.next_id;
							st.next_id += 1;
							let mut e = ServerEntry::from_saved(
								id,
								SavedServer { host: srv.host, port: srv.port, name: srv.hostname, password: String::new() },
							);
							e.favorite = false;
							e.partner = srv.partner;
							e.online = true;
							e.players = srv.players;
							e.max_players = srv.max_players;
							e.gamemode = srv.gamemode;
							e.language = srv.language;
							e.passworded = srv.passworded;
							st.entries.push(e);
						}
						let count = st.entries.iter().filter(|e| !e.favorite).count();
						set_status(&ui, format!("{count} servers listed"), false);
					}
					Err(err) => set_status(&ui, err, true),
				}
				sync_ui(&ui, st);
			});
		});
	});
}

fn launch_with_password(ui: &Launcher, st: &mut AppState, id: i32, password_override: Option<String>) {
	let nick = match config::validate_nick(ui.global::<App>().get_nick().as_str()) {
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
		classic: st.cfg.theme == Theme::Classic,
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

	let nick = match config::validate_nick(ui.global::<App>().get_nick().as_str()) {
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
		ui.global::<App>().set_settings_game_path(st.cfg.game.clone().into());
		sync_ui(ui, &mut st);
		ui.global::<App>().set_modal_kind(4);
		set_status(ui, "Select your GTA: San Andreas – DE folder in Settings before connecting", true);
		return;
	}

	let exe = config::game_exe_path(Path::new(st.cfg.game.trim()));
	if !exe.is_file() {
		ui.global::<App>().set_settings_game_path(st.cfg.game.clone().into());
		sync_ui(ui, &mut st);
		ui.global::<App>().set_modal_kind(4);
		set_status(ui, format!("SanAndreas.exe not found at {}", exe.display()), true);
		return;
	}

	let prompt_info = st.entries.iter().find(|e| e.id == id).and_then(|e| {
		(e.passworded && e.saved.password.is_empty()).then(|| (e.display_hostname(), e.saved.address()))
	});
	if let Some((title, addr)) = prompt_info {
		st.prompt_target_id = Some(id);
		ui.global::<App>().set_prompt_server_title(title.into());
		ui.global::<App>().set_prompt_server_address(addr.into());
		ui.global::<App>().set_prompt_password(SharedString::default());
		ui.global::<App>().set_prompt_save_password(true);
		ui.global::<App>().set_modal_error(SharedString::default());
		sync_ui(ui, &mut st);
		ui.global::<App>().set_modal_kind(3);
		return;
	}

	launch_with_password(ui, &mut st, id, None);
	sync_ui(ui, &mut st);
}

pub fn run() -> Result<(), String> {
	let ui = Launcher::new().map_err(|e| e.to_string())?;
	let cfg = Config::load();
	ui.global::<App>().set_nick(cfg.nick.clone().into());
	ui.global::<App>().set_classic(cfg.theme == Theme::Classic);
	ui.global::<App>().set_can_browse_folder(cfg!(windows));

	let state = Rc::new(RefCell::new(AppState::from_config(cfg)));
	UI_STATE.with(|s| *s.borrow_mut() = Some(Rc::clone(&state)));
	{
		let mut st = state.borrow_mut();
		sync_ui(&ui, &mut st);
	}

	// Nickname edits
	{
		let state = Rc::clone(&state);
		ui.global::<App>().on_nick_edited(move |val| {
			let mut st = state.borrow_mut();
			st.cfg.nick = val.trim().to_owned();
			st.persist();
		});
	}

	// Filter & clear filter
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		ui.global::<App>().on_filter_edited(move |val| {
			let Some(ui) = weak.upgrade() else { return };
			let mut st = state.borrow_mut();
			st.filter = val.to_string();
			sync_ui(&ui, &mut st);
		});
	}
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		ui.global::<App>().on_clear_filter(move || {
			let Some(ui) = weak.upgrade() else { return };
			ui.global::<App>().set_filter_text(SharedString::default());
			let mut st = state.borrow_mut();
			st.filter.clear();
			sync_ui(&ui, &mut st);
		});
	}

	// Column sorting
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		ui.global::<App>().on_toggle_sort(move |col| {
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
		ui.global::<App>().on_select_server(move |id| {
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
		ui.global::<App>().on_connect_selected(move || {
			let Some(ui) = weak.upgrade() else { return };
			initiate_connect(&ui, &state, None);
		});
	}
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		ui.global::<App>().on_connect_server(move |id| {
			let Some(ui) = weak.upgrade() else { return };
			initiate_connect(&ui, &state, Some(id));
		});
	}

	// Refresh all
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		ui.global::<App>().on_refresh_all(move || {
			let Some(ui) = weak.upgrade() else { return };
			refresh_all_servers(&ui, &state, true);
		});
	}

	// Add / Edit / Remove Server
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		ui.global::<App>().on_open_add_server(move || {
			let Some(ui) = weak.upgrade() else { return };
			state.borrow_mut().editing_id = None;
			ui.global::<App>().set_server_input_address(SharedString::default());
			ui.global::<App>().set_server_input_password(SharedString::default());
			ui.global::<App>().set_server_show_password(false);
			ui.global::<App>().set_modal_error(SharedString::default());
			ui.global::<App>().set_modal_kind(1);
		});
	}
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		ui.global::<App>().on_open_edit_server(move || {
			let Some(ui) = weak.upgrade() else { return };
			let mut st = state.borrow_mut();
			let Some(id) = st.selected_id else { return };
			let Some(entry) = st.entries.iter().find(|e| e.id == id && e.favorite).cloned() else { return };
			st.editing_id = Some(id);
			ui.global::<App>().set_server_input_address(entry.saved.address().into());
			ui.global::<App>().set_server_input_password(entry.saved.password.into());
			ui.global::<App>().set_server_show_password(false);
			ui.global::<App>().set_modal_error(SharedString::default());
			ui.global::<App>().set_modal_kind(2);
		});
	}
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		ui.global::<App>().on_submit_server_modal(move || {
			let Some(ui) = weak.upgrade() else { return };
			let addr_raw = ui.global::<App>().get_server_input_address().to_string();
			let pass_raw = ui.global::<App>().get_server_input_password().to_string();
			let (host, port) = match config::parse_address(&addr_raw) {
				Ok(hp) => hp,
				Err(err) => {
					ui.global::<App>().set_modal_error(err.into());
					return;
				}
			};

			let mut query_target: Option<i32> = None;
			{
				let mut st = state.borrow_mut();
				if let Some(edit_id) = st.editing_id {
					if st.entries.iter().any(|e| {
						e.favorite && e.id != edit_id && e.saved.host.eq_ignore_ascii_case(&host) && e.saved.port == port
					}) {
						ui.global::<App>().set_modal_error("That server is already in your favourites.".into());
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
					.find(|e| e.favorite && e.saved.host.eq_ignore_ascii_case(&host) && e.saved.port == port)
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

			ui.global::<App>().set_modal_kind(0);
			if let Some(id) = query_target {
				dispatch_queries(&ui, &state, vec![(id, true)]);
			}
		});
	}
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		ui.global::<App>().on_remove_selected(move || {
			let Some(ui) = weak.upgrade() else { return };
			let next_query = {
				let mut st = state.borrow_mut();
				let Some(sel_id) = st.selected_id else { return };
				let Some(pos) = st.entries.iter().position(|e| e.id == sel_id && e.favorite) else { return };
				let removed = st.entries.remove(pos);
				st.selected_id = None;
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
		ui.global::<App>().on_submit_password_prompt(move || {
			let Some(ui) = weak.upgrade() else { return };
			let pw = ui.global::<App>().get_prompt_password().to_string();
			if pw.is_empty() {
				ui.global::<App>().set_modal_error("Enter the server password.".into());
				return;
			}
			let remember = ui.global::<App>().get_prompt_save_password();
			let mut st = state.borrow_mut();
			let Some(target_id) = st.prompt_target_id.take() else {
				ui.global::<App>().set_modal_kind(0);
				return;
			};
			if remember {
				if let Some(entry) = st.entries.iter_mut().find(|e| e.id == target_id) {
					entry.saved.password = pw.clone();
				}
				st.persist();
			}
			ui.global::<App>().set_modal_kind(0);
			launch_with_password(&ui, &mut st, target_id, Some(pw));
			sync_ui(&ui, &mut st);
		});
	}

	// Settings modal
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		ui.global::<App>().on_open_settings(move || {
			let Some(ui) = weak.upgrade() else { return };
			let mut st = state.borrow_mut();
			ui.global::<App>().set_settings_game_path(st.cfg.game.clone().into());
			sync_ui(&ui, &mut st);
			ui.global::<App>().set_modal_kind(4);
		});
	}
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		ui.global::<App>().on_settings_game_edited(move |val| {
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
		ui.global::<App>().on_browse_game_folder(move || {
			let Some(ui) = weak.upgrade() else { return };
			if let Some(picked) = inject::pick_folder() {
				let path_str = picked.to_string_lossy().into_owned();
				ui.global::<App>().set_settings_game_path(path_str.clone().into());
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
		ui.global::<App>().on_select_theme(move |classic| {
			let Some(ui) = weak.upgrade() else { return };
			let mut st = state.borrow_mut();
			st.cfg.theme = if classic { Theme::Classic } else { Theme::Modern };
			st.persist();
			sync_ui(&ui, &mut st);
		});
	}
	{
		let weak = ui.as_weak();
		ui.global::<App>().on_close_modal(move || {
			if let Some(ui) = weak.upgrade() {
				ui.global::<App>().set_modal_kind(0);
			}
		});
	}

	// Kick off initial async query batch for saved favourites
	// Classic filter box, selected server actions and the periodic refresh of the selection.
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		ui.global::<App>().on_filters_changed(move || {
			let Some(ui) = weak.upgrade() else { return };
			let mut st = state.borrow_mut();
			st.filter_mode = ui.global::<App>().get_filter_mode().to_string();
			st.filter_language = ui.global::<App>().get_filter_language().to_string();
			st.filter_not_full = ui.global::<App>().get_filter_not_full();
			st.filter_not_empty = ui.global::<App>().get_filter_not_empty();
			st.filter_no_password = ui.global::<App>().get_filter_no_password();
			sync_ui(&ui, &mut st);
		});
	}
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		ui.global::<App>().on_refresh_selected(move || {
			let Some(ui) = weak.upgrade() else { return };
			let id = state.borrow().selected_id;
			if let Some(id) = id {
				dispatch_queries(&ui, &state, vec![(id, true)]);
			}
		});
	}
	{
		let state = Rc::clone(&state);
		ui.global::<App>().on_copy_server_info(move || {
			let st = state.borrow();
			let Some(e) = st.selected_id.and_then(|id| st.entries.iter().find(|e| e.id == id)) else { return };
			let row = e.to_row(true);
			set_clipboard(&format!(
				"HostName: {}\r\nAddress: {}\r\nPlayers: {}\r\nPing: {}\r\nMode: {}\r\nLanguage: {}",
				row.hostname, row.address, row.players_text, row.ping_text, e.gamemode, e.language
			));
		});
	}
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		ui.global::<App>().on_tab_changed(move |tab| {
			let Some(ui) = weak.upgrade() else { return };
			let load = {
				let mut st = state.borrow_mut();
				st.tab = tab;
				st.selected_id = None;
				sync_ui(&ui, &mut st);
				tab != 0 && !st.master_loaded
			};
			if load {
				master_update(&ui, &state);
			}
		});
	}
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		ui.global::<App>().on_master_update(move || {
			let Some(ui) = weak.upgrade() else { return };
			master_update(&ui, &state);
		});
	}
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		ui.global::<App>().on_add_to_favorites(move || {
			let Some(ui) = weak.upgrade() else { return };
			let mut st = state.borrow_mut();
			let Some(src) = st.selected_id.and_then(|id| st.entries.iter().find(|e| e.id == id)).cloned() else { return };
			let address = src.saved.address();
			if st.entries.iter().any(|e| e.favorite && e.saved.address().eq_ignore_ascii_case(&address)) {
				set_status(&ui, format!("{address} is already in your favourites"), false);
				return;
			}
			let mut fav = src;
			fav.id = st.next_id;
			st.next_id += 1;
			fav.favorite = true;
			fav.partner = false;
			st.entries.push(fav);
			st.persist();
			sync_ui(&ui, &mut st);
			set_status(&ui, format!("Added {address} to your favourites"), false);
		});
	}
	ui.global::<App>().on_open_url(|url| open_url(&url));
	ui.global::<App>().on_quit(|| {
		let _ = slint::quit_event_loop();
	});
	let selection_timer = slint::Timer::default();
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		selection_timer.start(slint::TimerMode::Repeated, SELECTED_REFRESH, move || {
			let Some(ui) = weak.upgrade() else { return };
			let target = {
				let st = state.borrow();
				st.selected_id.filter(|id| st.entries.iter().any(|e| e.id == *id && !e.querying))
			};
			if let Some(id) = target {
				dispatch_queries(&ui, &state, vec![(id, true)]);
			}
		});
	}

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

#[cfg(windows)]
fn set_clipboard(text: &str) {
	use windows_sys::Win32::System::DataExchange::{CloseClipboard, EmptyClipboard, OpenClipboard, SetClipboardData};
	use windows_sys::Win32::Foundation::GlobalFree;
	use windows_sys::Win32::System::Memory::{GMEM_MOVEABLE, GlobalAlloc, GlobalLock, GlobalUnlock};
	const CF_UNICODETEXT: u32 = 13;
	let wide: Vec<u16> = text.encode_utf16().chain(std::iter::once(0)).collect();
	unsafe {
		if OpenClipboard(std::ptr::null_mut()) == 0 {
			return;
		}
		EmptyClipboard();
		let mem = GlobalAlloc(GMEM_MOVEABLE, wide.len() * 2);
		if !mem.is_null() {
			let dst = GlobalLock(mem) as *mut u16;
			if !dst.is_null() {
				std::ptr::copy_nonoverlapping(wide.as_ptr(), dst, wide.len());
				GlobalUnlock(mem);
				if SetClipboardData(CF_UNICODETEXT, mem as _).is_null() {
					GlobalFree(mem);
				}
			}
		}
		CloseClipboard();
	}
}

#[cfg(not(windows))]
fn set_clipboard(_text: &str) {}

#[cfg(windows)]
fn open_url(url: &str) {
	use windows_sys::Win32::UI::Shell::ShellExecuteW;
	use windows_sys::Win32::UI::WindowsAndMessaging::SW_SHOWNORMAL;
	if !(url.starts_with("http://") || url.starts_with("https://")) {
		return;
	}
	let wide = |s: &str| s.encode_utf16().chain(std::iter::once(0)).collect::<Vec<u16>>();
	let (verb, target) = (wide("open"), wide(url));
	unsafe {
		ShellExecuteW(std::ptr::null_mut(), verb.as_ptr(), target.as_ptr(), std::ptr::null(), std::ptr::null(), SW_SHOWNORMAL);
	}
}

#[cfg(not(windows))]
fn open_url(_url: &str) {}
