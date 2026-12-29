use std::cell::RefCell;
use std::cmp::Ordering;
use std::path::{Path, PathBuf};
use std::rc::Rc;
use std::sync::Arc;
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering as AtomicOrdering};
use std::time::Duration;

use slint::{ComponentHandle, Model, ModelRc, SharedString, VecModel};

use crate::config::{self, Config, DxMode, SavedServer, Theme};
use crate::inject;
use crate::launch_state::{LaunchState, LaunchTracker, LaunchTransition, ProcessObservation};
use crate::master;
use crate::query::{self, PlayerInfo, QueryJob, QuerySnapshot, Rule};
use crate::ui::{App, Launcher, PlayerRow, RuleRow, ServerRow};

const QUERY_TIMEOUT: Duration = Duration::from_millis(900);
const SYNC_COALESCE_INTERVAL: Duration = Duration::from_millis(60);
const PING_HISTORY: usize = 100;
// The browser re-queries the selected server this often, like samp.exe.
const SELECTED_REFRESH: Duration = Duration::from_secs(2);
const WATCHER_POLL_IDLE: Duration = Duration::from_millis(1500);
const WATCHER_POLL_LAUNCHING: Duration = Duration::from_millis(200);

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
	pub name_lc: String,
	pub addr_lc: String,
	pub mode_lc: String,
	pub lang_lc: String,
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
		let mut entry = Self {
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
			name_lc: String::new(),
			addr_lc: String::new(),
			mode_lc: String::new(),
			lang_lc: String::new(),
			player_list: None,
			rules: Vec::new(),
			ping_history: Vec::new(),
			favorite: true,
			partner: false,
		};
		entry.refresh_sort_keys();
		entry
	}

	pub(crate) fn refresh_sort_keys(&mut self) {
		self.name_lc = self.display_hostname().to_ascii_lowercase();
		self.addr_lc = self.saved.address().to_ascii_lowercase();
		self.mode_lc = self.gamemode.to_ascii_lowercase();
		self.lang_lc = self.language.to_ascii_lowercase();
	}

	pub fn display_hostname(&self) -> String {
		if !self.saved.name.trim().is_empty() {
			return self.saved.name.clone();
		}
		if !self.queried_once {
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

		let ping_text = match (self.online, self.ping_ms) {
			(true, Some(ms)) => {
				if classic {
					ms.to_string()
				} else {
					format!("{ms} ms")
				}
			}
			_ if classic && !self.queried_once => "0".into(),
			_ => {
				if classic {
					"-".into()
				} else {
					"—".into()
				}
			}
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
			gamemode: if self.gamemode.is_empty() && !classic { "—".into() } else { self.gamemode.clone().into() },
			language: if self.language.is_empty() && !classic { "—".into() } else { self.language.clone().into() },
			passworded: self.passworded || !self.saved.password.is_empty(),
			online: self.online,
			querying: self.querying,
			queried_once: self.queried_once,
		}
	}
}

#[derive(Clone, Debug)]
pub(crate) enum PendingMessageAction {
	None,
	LocateClassicGame { target_id: i32, password: Option<String> },
	ConfirmExportOverwrite(PathBuf),
}

#[derive(Clone, Debug)]
struct WatcherShared {
	/// Packed `(state: u8) << 32 | (pid: u32)` so watcher reads never tear across state/PID transitions.
	state_pid: Arc<AtomicU64>,
	stop: Arc<AtomicBool>,
	signal: Arc<inject::WakeSignal>,
}

impl WatcherShared {
	fn pack(state: LaunchState, pid: Option<u32>) -> u64 {
		((state as u64) << 32) | (pid.unwrap_or(0) as u64)
	}

	fn unpack(packed: u64) -> (LaunchState, Option<u32>) {
		let state = LaunchState::from_u8((packed >> 32) as u8);
		let pid_raw = packed as u32;
		(state, (pid_raw != 0).then_some(pid_raw))
	}

	fn new() -> Self {
		Self {
			state_pid: Arc::new(AtomicU64::new(Self::pack(LaunchState::Idle, None))),
			stop: Arc::new(AtomicBool::new(false)),
			signal: Arc::new(inject::WakeSignal::new()),
		}
	}

	fn load(&self) -> (LaunchState, Option<u32>) {
		Self::unpack(self.state_pid.load(AtomicOrdering::Acquire))
	}

	fn sync_from(&self, tracker: &LaunchTracker) {
		let next = Self::pack(tracker.state(), tracker.tracked_pid());
		let prev = self.state_pid.swap(next, AtomicOrdering::AcqRel);
		if prev != next {
			self.signal.wake();
		}
	}

	fn shutdown(&self) {
		self.stop.store(true, AtomicOrdering::Release);
		self.signal.wake();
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
	players_model: Rc<VecModel<PlayerRow>>,
	rules_model: Rc<VecModel<RuleRow>>,
	cached_game_path: Option<String>,
	cached_game_valid: bool,
	cached_game_hint: String,
	pub prompt_target_id: Option<i32>,
	pub pending_import_path: Option<PathBuf>,
	pub pending_export_path: Option<PathBuf>,
	pub pending_msg_action: PendingMessageAction,
	pub pending_nick_connect: Option<(i32, Option<String>)>,
	pub launch: LaunchTracker,
	watcher: WatcherShared,
	selection_timer: Option<slint::Timer>,
	sync_coalesce_timer: Option<slint::Timer>,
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
			players_model: Rc::new(VecModel::default()),
			rules_model: Rc::new(VecModel::default()),
			cached_game_path: None,
			cached_game_valid: false,
			cached_game_hint: String::new(),
			filter_mode: String::new(),
			filter_language: String::new(),
			sort_col: 0,
			sort_asc: true,
			pending_queries: 0,
			dirty_hostnames: false,
			editing_id: None,
			prompt_target_id: None,
			pending_import_path: None,
			pending_export_path: None,
			pending_msg_action: PendingMessageAction::None,
			pending_nick_connect: None,
			launch: LaunchTracker::new(),
			watcher: WatcherShared::new(),
			selection_timer: None,
			sync_coalesce_timer: None,
		}
	}

	fn persist(&mut self) {
		self.cfg.servers = self.entries.iter().filter(|e| e.favorite).map(|e| e.saved.clone()).collect();
		self.dirty_hostnames = false;
		self.cfg.save();
	}

	pub fn visible_indices(&self) -> Vec<usize> {
		let needle = self.filter.trim().to_ascii_lowercase();
		let want_mode = self.filter_mode.trim().to_ascii_lowercase();
		let want_lang = self.filter_language.trim().to_ascii_lowercase();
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
				if (self.filter_not_full && e.max_players > 0 && e.players >= e.max_players)
					|| (self.filter_not_empty && e.players == 0)
					|| (self.filter_no_password && e.passworded)
				{
					return false;
				}
				if (!want_mode.is_empty() && !e.mode_lc.contains(&want_mode))
					|| (!want_lang.is_empty() && !e.lang_lc.contains(&want_lang))
				{
					return false;
				}
				if needle.is_empty() {
					return true;
				}
				e.name_lc.contains(&needle)
					|| e.addr_lc.contains(&needle)
					|| e.mode_lc.contains(&needle)
					|| e.lang_lc.contains(&needle)
			})
			.map(|(idx, _)| idx)
			.collect();

		if self.sort_col != 0 {
			indices.sort_by(|&a, &b| {
				let ea = &self.entries[a];
				let eb = &self.entries[b];
				let ord = match self.sort_col {
					1 => ea.name_lc.cmp(&eb.name_lc),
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
					4 => ea.mode_lc.cmp(&eb.mode_lc),
					5 => ea.lang_lc.cmp(&eb.lang_lc),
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
		entry.refresh_sort_keys();
	}
}

fn game_validation(raw: &str) -> (bool, String) {
	let trimmed = raw.trim();
	if trimmed.is_empty() {
		return (false, "Folder containing SanAndreas.exe".into());
	}
	let exe = config::game_exe_path(Path::new(trimmed));
	if exe.is_file() {
		(true, "SanAndreas.exe found".into())
	} else {
		(false, "SanAndreas.exe not found in this folder".into())
	}
}

fn set_status(ui: &Launcher, text: impl Into<SharedString>, is_error: bool) {
	ui.global::<App>().set_status_text(text.into());
	ui.global::<App>().set_status_is_error(is_error);
}

fn reset_modal_state(st: &mut AppState, ui: &Launcher) {
	st.pending_msg_action = PendingMessageAction::None;
	st.editing_id = None;
	st.prompt_target_id = None;
	st.pending_import_path = None;
	st.pending_export_path = None;
	st.pending_nick_connect = None;
	ui.global::<App>().set_modal_error(SharedString::default());
	ui.global::<App>().set_modal_kind(0);
}

fn show_classic_message(
	ui: &Launcher,
	st: &mut AppState,
	title: &str,
	text: impl Into<SharedString>,
	confirm: bool,
	action: PendingMessageAction,
) {
	st.pending_msg_action = action;
	ui.global::<App>().set_msg_title(title.into());
	ui.global::<App>().set_msg_text(text.into());
	ui.global::<App>().set_msg_kind(if confirm { 2 } else { 1 });
	ui.global::<App>().set_modal_kind(9);
}

fn update_model_in_place<T: Clone + PartialEq + 'static>(model: &VecModel<T>, next: Vec<T>) {
	if model.row_count() == next.len() {
		for (i, row) in next.into_iter().enumerate() {
			if model.row_data(i).as_ref() != Some(&row) {
				model.set_row_data(i, row);
			}
		}
	} else {
		model.set_vec(next);
	}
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
	update_model_in_place(&state.rows_model, rows);
	ui.global::<App>().set_total_servers(visible.len() as i32);
	ui.global::<App>().set_tab(state.tab);
	ui.global::<App>().set_master_loading(state.master_loading);

	let shown = || visible.iter().map(|&idx| &state.entries[idx]).filter(|e| e.online);
	let total_players: i32 = shown().map(|e| e.players as i32).sum();
	let total_slots: i32 = shown().map(|e| e.max_players.saturating_sub(e.players) as i32).sum();
	ui.global::<App>().set_total_players(total_players);
	ui.global::<App>().set_total_slots(total_slots);
	ui.global::<App>().set_classic_has_status(!visible.is_empty() || state.master_loaded);
	ui.global::<App>().set_sort_col(state.sort_col);
	ui.global::<App>().set_sort_asc(state.sort_asc);
	ui.global::<App>().set_refreshing(state.pending_queries > 0);
	let launch_state = state.launch.state();
	let launch_code = launch_state.as_i32();
	if ui.global::<App>().get_launch_state() != launch_code {
		ui.global::<App>().set_launch_state(launch_code);
	}
	if let Some(timer) = state.selection_timer.as_ref() {
		if launch_state.should_run_background_timers() {
			if !timer.running() {
				timer.restart();
			}
		} else if timer.running() {
			timer.stop();
		}
	}

	if state.cached_game_path.as_deref() != Some(state.cfg.game.as_str()) {
		let (game_ok, game_hint) = game_validation(&state.cfg.game);
		state.cached_game_path = Some(state.cfg.game.clone());
		state.cached_game_valid = game_ok;
		state.cached_game_hint = game_hint;
	}
	ui.global::<App>().set_game_valid(state.cached_game_valid);
	ui.global::<App>().set_settings_game_valid(state.cached_game_valid);
	if ui.global::<App>().get_settings_game_hint().as_str() != state.cached_game_hint.as_str() {
		ui.global::<App>().set_settings_game_hint(state.cached_game_hint.clone().into());
	}

	let selected_entry = state.selected_id.and_then(|id| state.entries.iter().find(|e| e.id == id));
	if let Some(entry) = selected_entry {
		let row = entry.to_row(classic);
		ui.global::<App>().set_selected_id(entry.id);
		ui.global::<App>().set_has_selection(true);
		ui.global::<App>().set_sel_hostname(row.hostname);
		ui.global::<App>().set_sel_address(row.address);
		ui.global::<App>().set_sel_players(row.players_text);
		ui.global::<App>().set_sel_ping(row.ping_text);
		ui.global::<App>().set_sel_gamemode(entry.gamemode.clone().into());
		ui.global::<App>().set_sel_language(entry.language.clone().into());
		ui.global::<App>().set_sel_passworded(entry.passworded || !entry.saved.password.is_empty());
		ui.global::<App>().set_sel_online(entry.online);
		ui.global::<App>().set_selected_is_favorite(entry.favorite);
		let weburl = entry
			.rules
			.iter()
			.find(|r| r.name.eq_ignore_ascii_case("weburl"))
			.map(|r| r.value.as_str())
			.unwrap_or("");
		if ui.global::<App>().get_sel_weburl().as_str() != weburl {
			ui.global::<App>().set_sel_weburl(weburl.into());
		}
		let (path, axis) = ping_path(&entry.ping_history);
		if ui.global::<App>().get_sel_ping_path().as_str() != path.as_str() {
			ui.global::<App>().set_sel_ping_path(path.into());
		}
		ui.global::<App>().set_sel_ping_max(axis as i32);

		let player_rows: Vec<PlayerRow> = entry
			.player_list
			.as_deref()
			.unwrap_or(&[])
			.iter()
			.map(|p| PlayerRow { name: p.name.clone().into(), score: p.score.to_string().into() })
			.collect();
		let players_hint = if entry.querying && !entry.queried_once {
			"Querying...".to_owned()
		} else if !entry.online {
			if entry.queried_once { "Offline".into() } else { "Querying...".into() }
		} else if entry.players == 0 {
			"No players online".into()
		} else if entry.player_list.is_none() && entry.players > 100 {
			format!("{} online (list unavailable over 100)", entry.players)
		} else {
			"No players online".into()
		};
		update_model_in_place(&state.players_model, player_rows);
		if ui.global::<App>().get_sel_players_empty_hint().as_str() != players_hint.as_str() {
			ui.global::<App>().set_sel_players_empty_hint(players_hint.into());
		}

		let rule_rows: Vec<RuleRow> = entry
			.rules
			.iter()
			.map(|r| RuleRow { name: r.name.clone().into(), value: r.value.clone().into() })
			.collect();
		let rules_hint = if entry.querying && !entry.queried_once {
			"Querying..."
		} else if !entry.online {
			if entry.queried_once { "Offline" } else { "Querying..." }
		} else {
			"No rules"
		};
		update_model_in_place(&state.rules_model, rule_rows);
		if ui.global::<App>().get_sel_rules_empty_hint().as_str() != rules_hint {
			ui.global::<App>().set_sel_rules_empty_hint(rules_hint.into());
		}
	} else {
		ui.global::<App>().set_selected_id(-1);
		ui.global::<App>().set_has_selection(false);
		update_model_in_place(&state.players_model, Vec::new());
		update_model_in_place(&state.rules_model, Vec::new());
		if !ui.global::<App>().get_sel_weburl().is_empty() {
			ui.global::<App>().set_sel_weburl(SharedString::default());
		}
		if !ui.global::<App>().get_sel_ping_path().is_empty() {
			ui.global::<App>().set_sel_ping_path(SharedString::default());
		}
		ui.global::<App>().set_sel_ping_max(10);
	}
}

/// Ping history as path commands in a 1000x1000 box (one slot per sample) and the chart's axis maximum.
fn ping_path(history: &[u32]) -> (String, u32) {
	// Ping chart axis in Classic rounds up to 40 minimum or nice 3-interval step (e.g. 60, 120, 300).
	let peak = history.iter().copied().max().unwrap_or(0);
	let axis = if peak == 0 {
		40
	} else if peak <= 10 {
		10
	} else {
		peak.div_ceil(10) * 10
	};
	let mut path = String::new();
	for (i, ping) in history.iter().enumerate() {
		let x = i as f32 * 1000.0 / (PING_HISTORY - 1) as f32;
		let y = 1000.0 - *ping as f32 * 1000.0 / axis as f32;
		path.push_str(&format!("{} {x:.1} {y:.1} ", if i == 0 { 'M' } else { 'L' }));
	}
	if history.len() == 1 {
		let y = 1000.0 - peak as f32 * 1000.0 / axis as f32;
		path = format!("M 0.0 {y:.1} L 1000.0 {y:.1}");
	}
	(path, axis)
}

fn dispatch_queries(ui: &Launcher, state: &Rc<RefCell<AppState>>, targets: Vec<(i32, bool)>, show_refreshing: bool) {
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
				if show_refreshing {
					st.pending_queries += 1;
				}
			}
		}
		if show_refreshing {
			sync_ui(ui, &mut st);
		}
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
		let weak_for_timer = weak.clone();
		invoke_with_state(weak.clone(), move |ui, st| {
			if show_refreshing {
				st.pending_queries = st.pending_queries.saturating_sub(1);
			}
			st.apply_snapshot(job_id as i32, include_details, res);
			if st.pending_queries == 0 && st.dirty_hostnames {
				st.persist();
			}
			if st.pending_queries == 0 {
				if let Some(timer) = st.sync_coalesce_timer.as_ref() {
					timer.stop();
				}
				sync_ui(ui, st);
			} else {
				let timer = st.sync_coalesce_timer.get_or_insert_with(slint::Timer::default);
				if !timer.running() {
					let weak_flush = weak_for_timer.clone();
					timer.start(slint::TimerMode::SingleShot, SYNC_COALESCE_INTERVAL, move || {
						invoke_with_state(weak_flush.clone(), |ui, st| {
							sync_ui(ui, st);
						});
					});
				}
			}
		});
	});
}

thread_local! {
	// The UI thread's state; async worker results reach it through invoke_with_state.
	static UI_STATE: RefCell<Option<Rc<RefCell<AppState>>>> = const { RefCell::new(None) };
}

fn invoke_with_state(weak: slint::Weak<Launcher>, f: impl FnOnce(&Launcher, &mut AppState) + Send + 'static) {
	let _ = slint::invoke_from_event_loop(move || {
		let Some(ui) = weak.upgrade() else { return };
		let mut deferred = Some(f);
		let mut busy = false;
		UI_STATE.with(|s| {
			if let Some(rc) = s.borrow().as_ref() {
				match rc.try_borrow_mut() {
					Ok(mut st) => {
						if let Some(f) = deferred.take() {
							f(&ui, &mut st);
						}
					}
					Err(_) => {
						busy = true;
					}
				}
			}
		});
		if busy && let Some(f) = deferred {
			invoke_with_state(weak, f);
		}
	});
}

fn refresh_all_servers(ui: &Launcher, state: &Rc<RefCell<AppState>>) {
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
	set_status(ui, "Ready", false);
	dispatch_queries(ui, state, targets, true);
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
	set_status(ui, "Ready", false);
	let weak = ui.as_weak();
	std::thread::spawn(move || {
		let result = master::fetch();
		invoke_with_state(weak, move |ui, st| {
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
							SavedServer { host: srv.host, port: srv.port, name: srv.hostname, ..SavedServer::default() },
						);
						e.favorite = false;
						e.partner = srv.partner;
						e.online = true;
						e.players = srv.players;
						e.max_players = srv.max_players;
						e.gamemode = srv.gamemode;
						e.language = srv.language;
						e.passworded = srv.passworded;
						e.refresh_sort_keys();
						st.entries.push(e);
					}
					set_status(ui, "Ready", false);
				}
				Err(err) => set_status(ui, err, true),
			}
			sync_ui(ui, st);
		});
	});
}

fn launch_with_password(ui: &Launcher, st: &mut AppState, id: i32, password_override: Option<String>) {
	if !st.launch.can_launch() {
		return;
	}
	let classic = st.cfg.theme == Theme::Classic;
	let raw_nick = ui.global::<App>().get_nick().to_string();
	if classic && raw_nick.trim().is_empty() {
		st.pending_nick_connect = Some((id, password_override));
		ui.global::<App>().set_nick_prompt(SharedString::default());
		ui.global::<App>().set_modal_error(SharedString::default());
		ui.global::<App>().set_modal_kind(8);
		return;
	}
	let nick = match config::validate_nick(&raw_nick) {
		Ok(n) => n,
		Err(msg) => {
			if classic {
				show_classic_message(ui, st, "Error", msg, false, PendingMessageAction::None);
			} else {
				set_status(ui, msg, true);
			}
			return;
		}
	};
	st.cfg.nick = nick.clone();
	st.persist();

	let Some(entry) = st.entries.iter().find(|e| e.id == id).cloned() else {
		if !classic {
			set_status(ui, "Select a server", true);
		}
		return;
	};

	let exe = config::game_exe_path(Path::new(st.cfg.game.trim()));
	if !exe.is_file() {
		if classic {
			let shown_exe = if st.cfg.game.trim().is_empty() {
				"SanAndreas.exe".to_owned()
			} else {
				exe.display().to_string()
			};
			show_classic_message(
				ui,
				st,
				"Error",
				format!("GTA: San Andreas executable not found.\n({shown_exe})\n\nPlease locate it now."),
				false,
				PendingMessageAction::LocateClassicGame { target_id: id, password: password_override },
			);
		} else {
			ui.global::<App>().set_settings_game_path(st.cfg.game.clone().into());
			sync_ui(ui, st);
			set_status(ui, "Ready", false);
			ui.global::<App>().set_modal_kind(4);
		}
		return;
	}

	let password = password_override
		.filter(|p| !p.is_empty())
		.or_else(|| (!entry.saved.password.is_empty()).then(|| entry.saved.password.clone()));
	let args = crate::Args {
		nick,
		host: entry.saved.host,
		port: entry.saved.port,
		password,
		game: PathBuf::from(st.cfg.game.trim()),
		classic,
		dx_mode: st.cfg.dx_mode,
		game_args: Vec::new(),
	};

	if !st.launch.begin_launch() {
		return;
	}
	st.watcher.sync_from(&st.launch);
	if !classic {
		set_status(ui, "Launching game...", false);
	}
	sync_ui(ui, st);

	enum LaunchOutcome {
		Started(u32),
		AlreadyRunning(u32),
		Failed(String),
	}

	let weak = ui.as_weak();
	std::thread::spawn(move || {
		let outcome = if let Some(existing_pid) = inject::find_game_process() {
			LaunchOutcome::AlreadyRunning(existing_pid)
		} else {
			match crate::start(&args) {
				Ok(pid) => LaunchOutcome::Started(pid),
				Err(e) => LaunchOutcome::Failed(e),
			}
		};
		invoke_with_state(weak, move |ui, st| {
			let classic = st.cfg.theme == Theme::Classic;
			match outcome {
				LaunchOutcome::Started(pid) => {
					st.launch.attach_launched_pid(pid);
					st.watcher.sync_from(&st.launch);
				}
				LaunchOutcome::AlreadyRunning(pid) => {
					st.launch.attach_existing_running(pid);
					st.watcher.sync_from(&st.launch);
					if !classic {
						set_status(ui, "Ready", false);
					}
				}
				LaunchOutcome::Failed(e) => {
					st.launch.launch_failed();
					st.watcher.sync_from(&st.launch);
					if classic {
						show_classic_message(ui, st, "Error", e, false, PendingMessageAction::None);
					} else {
						set_status(ui, e, true);
					}
				}
			}
			sync_ui(ui, st);
		});
	});
}

fn initiate_connect(ui: &Launcher, state: &Rc<RefCell<AppState>>, target_id: Option<i32>) {
	let mut st = state.borrow_mut();
	if !st.launch.can_launch() {
		return;
	}
	if let Some(id) = target_id {
		st.selected_id = Some(id);
	}
	let classic = st.cfg.theme == Theme::Classic;

	let Some(id) = st.selected_id else {
		if !classic {
			set_status(ui, "Select a server", true);
		}
		return;
	};

	if classic {
		// Exact SA-MP 0.3.7 ConnectClick order: 1) Server Password InputQuery if passworded, 2) Who are you? if Name empty, 3) exe check + launch.
		let pw_info = st.entries.iter().find(|e| e.id == id).and_then(|e| {
			e.passworded.then(|| (e.display_hostname(), e.saved.password.clone()))
		});
		if let Some((title, saved_pw)) = pw_info {
			st.prompt_target_id = Some(id);
			ui.global::<App>().set_prompt_server_title(title.into());
			ui.global::<App>().set_prompt_password(saved_pw.into());
			ui.global::<App>().set_modal_error(SharedString::default());
			sync_ui(ui, &mut st);
			ui.global::<App>().set_modal_kind(3);
			return;
		}
		launch_with_password(ui, &mut st, id, None);
		sync_ui(ui, &mut st);
		return;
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

	let exe_ok = !st.cfg.game.trim().is_empty() && config::game_exe_path(Path::new(st.cfg.game.trim())).is_file();
	if !exe_ok {
		ui.global::<App>().set_settings_game_path(st.cfg.game.clone().into());
		sync_ui(ui, &mut st);
		set_status(ui, "Ready", false);
		ui.global::<App>().set_modal_kind(4);
		return;
	}

	let prompt_info = st.entries.iter().find(|e| e.id == id).and_then(|e| {
		(e.passworded && e.saved.password.is_empty()).then(|| e.display_hostname())
	});
	if let Some(title) = prompt_info {
		st.prompt_target_id = Some(id);
		ui.global::<App>().set_prompt_server_title(title.into());
		ui.global::<App>().set_prompt_password(SharedString::default());
		ui.global::<App>().set_modal_error(SharedString::default());
		sync_ui(ui, &mut st);
		ui.global::<App>().set_modal_kind(3);
		return;
	}

	launch_with_password(ui, &mut st, id, None);
	sync_ui(ui, &mut st);
}

fn dispatch_watcher_observation(weak: &slint::Weak<Launcher>, obs: ProcessObservation) {
	invoke_with_state(weak.clone(), move |ui, st| {
		let transition = st.launch.poll_update(obs);
		st.watcher.sync_from(&st.launch);
		if let Some(tr) = transition {
			let classic = st.cfg.theme == Theme::Classic;
			match tr {
				LaunchTransition::EnteredRunning => {
					if !classic && !ui.global::<App>().get_status_is_error() {
						set_status(ui, "Ready", false);
					}
				}
				LaunchTransition::ExitedToIdle => {
					if !classic && !ui.global::<App>().get_status_is_error() {
						set_status(ui, "Ready", false);
					}
				}
				LaunchTransition::EarlyExitToIdle => {
					if !classic {
						set_status(ui, "Game exited before starting", true);
					}
				}
			}
			sync_ui(ui, st);
		}
	});
}

fn spawn_game_watcher(ui: &Launcher, watcher: WatcherShared) {
	let weak = ui.as_weak();
	std::thread::spawn(move || {
		while !watcher.stop.load(AtomicOrdering::Acquire) {
			let (state, pid) = watcher.load();

			match state {
				// Running: block in the kernel on the game process handle (0% CPU, 0 wineserver calls).
				LaunchState::Running => {
					if let Some(tracked_pid) = pid {
						match watcher.signal.wait_process_exit(tracked_pid) {
							inject::ProcessWaitOutcome::Woken => continue,
							inject::ProcessWaitOutcome::Exited | inject::ProcessWaitOutcome::OpenFailed => {
								if watcher.stop.load(AtomicOrdering::Acquire) {
									break;
								}
								let external_game_pid = inject::find_game_process();
								dispatch_watcher_observation(
									&weak,
									ProcessObservation {
										observed_pid: Some(tracked_pid),
										tracked_alive: false,
										tracked_window_visible: false,
										external_game_pid,
									},
								);
								// Wait briefly for the UI thread to process the transition before re-evaluating.
								watcher.signal.wait_timeout(WATCHER_POLL_IDLE);
							}
						}
					} else {
						watcher.signal.wait_timeout(WATCHER_POLL_IDLE);
					}
				}
				// Launching: poll window visibility only until the game window appears or process exits.
				LaunchState::Launching => {
					if let Some(tracked_pid) = pid {
						let tracked_alive = inject::is_process_alive(tracked_pid);
						let tracked_window_visible = if tracked_alive && state.should_poll_game_window() {
							inject::has_visible_game_window(tracked_pid)
						} else {
							false
						};
						if !tracked_alive || tracked_window_visible {
							let external_game_pid = if !tracked_alive { inject::find_game_process() } else { None };
							dispatch_watcher_observation(
								&weak,
								ProcessObservation {
									observed_pid: Some(tracked_pid),
									tracked_alive,
									tracked_window_visible,
									external_game_pid,
								},
							);
						}
					}
					watcher.signal.wait_timeout(WATCHER_POLL_LAUNCHING);
				}
				// Idle: coarse check for an externally launched SanAndreas.exe.
				LaunchState::Idle => {
					if let Some(external_pid) = inject::find_game_process() {
						dispatch_watcher_observation(
							&weak,
							ProcessObservation {
								observed_pid: None,
								tracked_alive: false,
								tracked_window_visible: false,
								external_game_pid: Some(external_pid),
							},
						);
					}
					watcher.signal.wait_timeout(WATCHER_POLL_IDLE);
				}
			}
		}
	});
}

pub fn run(theme_override: Option<Theme>) -> Result<(), String> {
	inject::install_wine_event_loop_fix();
	let ui = Launcher::new().map_err(|e| e.to_string())?;
	let mut cfg = Config::load();
	if let Some(t) = theme_override {
		cfg.theme = t;
		cfg.save();
	}
	ui.global::<App>().set_nick(cfg.nick.clone().into());
	ui.global::<App>().set_classic(cfg.theme == Theme::Classic);
	ui.global::<App>().set_settings_dx12(cfg.dx_mode == DxMode::Dx12);
	ui.global::<App>().set_can_browse_folder(cfg!(windows));

	let preview_state = std::env::var("SAMPDE_PREVIEW_LAUNCH_STATE")
		.ok()
		.and_then(|s| LaunchState::from_preview_str(&s));

	let state = Rc::new(RefCell::new(AppState::from_config(cfg)));
	UI_STATE.with(|s| *s.borrow_mut() = Some(Rc::clone(&state)));
	let watcher_shared = {
		let mut st = state.borrow_mut();
		if let Some(preview) = preview_state {
			st.launch.set_preview_state(preview);
		}
		st.watcher.sync_from(&st.launch);
		ui.global::<App>().set_servers(ModelRc::from(Rc::clone(&st.rows_model)));
		ui.global::<App>().set_sel_player_rows(ModelRc::from(Rc::clone(&st.players_model)));
		ui.global::<App>().set_sel_rule_rows(ModelRc::from(Rc::clone(&st.rules_model)));
		sync_ui(&ui, &mut st);
		st.watcher.clone()
	};
	if preview_state.is_none() {
		spawn_game_watcher(&ui, watcher_shared.clone());
	}

	// Nickname edits
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		ui.global::<App>().on_nick_edited(move |val| {
			let mut st = state.borrow_mut();
			st.cfg.nick = val.trim().to_owned();
			st.persist();
			if let Some(ui) = weak.upgrade() {
				if ui.global::<App>().get_status_is_error() && !st.cfg.nick.is_empty() {
					set_status(&ui, "Ready", false);
				}
			}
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
			set_status(&ui, "Ready", false);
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
			set_status(&ui, "Ready", false);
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
			set_status(&ui, "Ready", false);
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
				set_status(&ui, "Ready", false);
				sync_ui(&ui, &mut st);
			}
			dispatch_queries(&ui, &state, vec![(id, true)], false);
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
	// Refresh all
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		ui.global::<App>().on_refresh_all(move || {
			let Some(ui) = weak.upgrade() else { return };
			refresh_all_servers(&ui, &state);
		});
	}

	// Add / Edit / Remove Server
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		ui.global::<App>().on_open_add_server(move || {
			let Some(ui) = weak.upgrade() else { return };
			if ui.global::<App>().get_status_is_error() {
				set_status(&ui, "Ready", false);
			}
			let prefill = {
				let mut st = state.borrow_mut();
				st.editing_id = None;
				// In SA-MP 0.3.7, Add Server on Internet/Hosted pre-fills the selected server's host:port.
				if st.cfg.theme == Theme::Classic && st.tab != 0 {
					st.selected_id
						.and_then(|id| st.entries.iter().find(|e| e.id == id))
						.map(|e| e.saved.address())
						.unwrap_or_default()
				} else {
					String::new()
				}
			};
			ui.global::<App>().set_server_input_address(prefill.into());
			ui.global::<App>().set_server_input_password(SharedString::default());
			ui.global::<App>().set_server_input_rcon(SharedString::default());
			ui.global::<App>().set_modal_error(SharedString::default());
			ui.global::<App>().set_modal_kind(1);
		});
	}
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		ui.global::<App>().on_open_edit_server(move || {
			let Some(ui) = weak.upgrade() else { return };
			if ui.global::<App>().get_status_is_error() {
				set_status(&ui, "Ready", false);
			}
			let mut st = state.borrow_mut();
			let Some(id) = st.selected_id else { return };
			let classic = st.cfg.theme == Theme::Classic;
			let Some(entry) = st.entries.iter().find(|e| e.id == id && (classic || e.favorite)).cloned() else { return };
			st.editing_id = Some(id);
			ui.global::<App>().set_server_input_address(entry.saved.address().into());
			ui.global::<App>().set_server_input_password(entry.saved.password.into());
			ui.global::<App>().set_server_input_rcon(entry.saved.rcon_password.into());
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
			let rcon_raw = ui.global::<App>().get_server_input_rcon().to_string();
			let classic = state.borrow().cfg.theme == Theme::Classic;
			if classic && state.borrow().editing_id.is_none() && addr_raw.trim().is_empty() {
				ui.global::<App>().set_modal_kind(0);
				return;
			}
			let (host, port) = match config::parse_address(&addr_raw) {
				Ok(hp) => hp,
				Err(err) => {
					if classic {
						ui.global::<App>().set_modal_kind(0);
					} else {
						ui.global::<App>().set_modal_error(err.into());
					}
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
						if !classic {
							ui.global::<App>().set_modal_error("Server already saved".into());
							return;
						}
					}
					let mut saved_pw = false;
					if let Some(entry) = st.entries.iter_mut().find(|e| e.id == edit_id) {
						let addr_changed = !classic && (!entry.saved.host.eq_ignore_ascii_case(&host) || entry.saved.port != port);
						if !classic {
							entry.saved.host = host.clone();
							entry.saved.port = port;
						}
						saved_pw = !pass_raw.is_empty();
						entry.saved.password = pass_raw;
						entry.saved.rcon_password = rcon_raw;
						if addr_changed {
							entry.saved.name.clear();
							entry.online = false;
							entry.queried_once = false;
							entry.player_list = None;
							entry.rules.clear();
							entry.refresh_sort_keys();
							query_target = Some(edit_id);
						}
					}
					if !classic && saved_pw {
						st.cfg.save_server_passwords = true;
					}
					st.editing_id = None;
					st.persist();
					sync_ui(&ui, &mut st);
					set_status(&ui, "Ready", false);
				} else if let Some(existing) = st
					.entries
					.iter_mut()
					.find(|e| e.favorite && e.saved.host.eq_ignore_ascii_case(&host) && e.saved.port == port)
				{
					if classic {
						ui.global::<App>().set_modal_kind(0);
						return;
					}
					let saved_pw = !pass_raw.is_empty();
					if saved_pw {
						existing.saved.password = pass_raw;
					}
					let id = existing.id;
					if !classic && saved_pw {
						st.cfg.save_server_passwords = true;
					}
					st.selected_id = Some(id);
					st.persist();
					sync_ui(&ui, &mut st);
					query_target = Some(id);
					set_status(&ui, "Ready", false);
				} else {
					let id = st.next_id;
					st.next_id += 1;
					let has_pw = !pass_raw.is_empty();
					st.entries.push(ServerEntry::from_saved(
						id,
						SavedServer { host: host.clone(), port, name: String::new(), password: pass_raw, rcon_password: rcon_raw },
					));
					if !classic && has_pw {
						st.cfg.save_server_passwords = true;
					}
					if st.tab == 0 {
						st.selected_id = Some(id);
					}
					st.persist();
					sync_ui(&ui, &mut st);
					query_target = Some(id);
					set_status(&ui, "Ready", false);
				}
			}

			ui.global::<App>().set_modal_kind(0);
			if let Some(id) = query_target {
				dispatch_queries(&ui, &state, vec![(id, true)], true);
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
				let _removed = st.entries.remove(pos);
				st.selected_id = None;
				st.persist();
				sync_ui(&ui, &mut st);
				set_status(&ui, "Ready", false);
				st.selected_id
			};
			if let Some(id) = next_query {
				dispatch_queries(&ui, &state, vec![(id, true)], false);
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
			let classic = state.borrow().cfg.theme == Theme::Classic;
			if !classic && pw.is_empty() {
				ui.global::<App>().set_modal_error("Enter the server password".into());
				return;
			}
			let remember = !classic || state.borrow().cfg.save_server_passwords;
			let mut st = state.borrow_mut();
			let Some(target_id) = st.prompt_target_id.take() else {
				ui.global::<App>().set_modal_kind(0);
				return;
			};
			if remember {
				if let Some(entry) = st.entries.iter_mut().find(|e| e.id == target_id) {
					entry.saved.password = pw.clone();
				}
				if !classic && !pw.is_empty() {
					st.cfg.save_server_passwords = true;
				}
				st.persist();
			}
			ui.global::<App>().set_modal_kind(0);
			launch_with_password(&ui, &mut st, target_id, Some(pw));
			sync_ui(&ui, &mut st);
		});
	}
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		ui.global::<App>().on_submit_nick_prompt(move || {
			let Some(ui) = weak.upgrade() else { return };
			let entered = ui.global::<App>().get_nick_prompt().trim().to_owned();
			let mut st = state.borrow_mut();
			let pending = st.pending_nick_connect.take();
			ui.global::<App>().set_modal_kind(0);
			if entered.is_empty() {
				return;
			}
			ui.global::<App>().set_nick(entered.clone().into());
			st.cfg.nick = entered;
			st.persist();
			if let Some((target_id, pw)) = pending {
				launch_with_password(&ui, &mut st, target_id, pw);
			}
			sync_ui(&ui, &mut st);
		});
	}

	// Settings modal
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		ui.global::<App>().on_open_settings(move || {
			let Some(ui) = weak.upgrade() else { return };
			if ui.global::<App>().get_status_is_error() {
				set_status(&ui, "Ready", false);
			}
			let mut st = state.borrow_mut();
			st.cached_game_path = None;
			ui.global::<App>().set_settings_game_path(st.cfg.game.clone().into());
			ui.global::<App>().set_settings_save_server_passwords(st.cfg.save_server_passwords);
			ui.global::<App>().set_settings_save_rcon_passwords(st.cfg.save_rcon_passwords);
			ui.global::<App>().set_settings_dx12(st.cfg.dx_mode == DxMode::Dx12);
			sync_ui(&ui, &mut st);
			ui.global::<App>().set_modal_kind(4);
		});
	}
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		ui.global::<App>().on_save_settings(move || {
			let Some(ui) = weak.upgrade() else { return };
			let mut st = state.borrow_mut();
			st.cfg.game = ui.global::<App>().get_settings_game_path().trim().to_owned();
			st.cfg.save_server_passwords = ui.global::<App>().get_settings_save_server_passwords();
			st.cfg.save_rcon_passwords = ui.global::<App>().get_settings_save_rcon_passwords();
			st.cfg.dx_mode = if ui.global::<App>().get_settings_dx12() { DxMode::Dx12 } else { DxMode::Dx11 };
			st.persist();
			sync_ui(&ui, &mut st);
			ui.global::<App>().set_modal_kind(0);
		});
	}
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		ui.global::<App>().on_select_dx_mode(move |dx12| {
			let Some(ui) = weak.upgrade() else { return };
			ui.global::<App>().set_settings_dx12(dx12);
			let mut st = state.borrow_mut();
			st.cfg.dx_mode = if dx12 { DxMode::Dx12 } else { DxMode::Dx11 };
			st.persist();
			sync_ui(&ui, &mut st);
		});
	}
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		ui.global::<App>().on_settings_game_edited(move |val| {
			let Some(ui) = weak.upgrade() else { return };
			let mut st = state.borrow_mut();
			if st.cfg.theme == Theme::Modern {
				st.cfg.game = val.trim().to_owned();
				st.persist();
				sync_ui(&ui, &mut st);
				if ui.global::<App>().get_game_valid() && ui.global::<App>().get_status_is_error() {
					set_status(&ui, "Ready", false);
				}
			}
		});
	}
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		ui.global::<App>().on_browse_game_folder(move || {
			let Some(ui) = weak.upgrade() else { return };
			let classic = state.borrow().cfg.theme == Theme::Classic;
			if let Some(picked) = inject::pick_folder(classic) {
				let path_str = picked.to_string_lossy().into_owned();
				ui.global::<App>().set_settings_game_path(path_str.clone().into());
				let mut st = state.borrow_mut();
				st.cfg.game = path_str;
				st.persist();
				sync_ui(&ui, &mut st);
				if ui.global::<App>().get_game_valid() && ui.global::<App>().get_status_is_error() {
					set_status(&ui, "Ready", false);
				}
			}
		});
	}
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		ui.global::<App>().on_import_favorites(move || {
			let Some(ui) = weak.upgrade() else { return };
			if let Some(path) = inject::pick_open_fav() {
				state.borrow_mut().pending_import_path = Some(path);
				ui.global::<App>().set_import_add_to_current(true);
				ui.global::<App>().set_modal_kind(6);
			}
		});
	}
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		ui.global::<App>().on_submit_import_favorites(move || {
			let Some(ui) = weak.upgrade() else { return };
			let add = ui.global::<App>().get_import_add_to_current();
			let path = state.borrow_mut().pending_import_path.take();
			ui.global::<App>().set_modal_kind(0);
			let Some(path) = path else { return };
			let bytes = match std::fs::read(&path) {
				Ok(b) => b,
				Err(_) => {
					let mut st = state.borrow_mut();
					show_classic_message(&ui, &mut st, "Error", "Invalid SA-MP file.", false, PendingMessageAction::None);
					return;
				}
			};
			let imported = match config::parse_fav(&bytes) {
				Ok(list) => list,
				Err(err) => {
					let mut st = state.borrow_mut();
					show_classic_message(&ui, &mut st, "Error", err, false, PendingMessageAction::None);
					return;
				}
			};
			let targets = {
				let mut st = state.borrow_mut();
				if !add {
					st.entries.retain(|e| !e.favorite);
					st.selected_id = None;
				}
				let mut new_ids = Vec::new();
				for srv in imported {
					if st.entries.iter().any(|e| e.favorite && e.saved.host.eq_ignore_ascii_case(&srv.host) && e.saved.port == srv.port) {
						continue;
					}
					let id = st.next_id;
					st.next_id += 1;
					st.entries.push(ServerEntry::from_saved(id, srv));
					new_ids.push(id);
				}
				st.persist();
				sync_ui(&ui, &mut st);
				let sel = st.selected_id;
				new_ids.into_iter().map(|id| (id, Some(id) == sel)).collect::<Vec<_>>()
			};
			if !targets.is_empty() {
				dispatch_queries(&ui, &state, targets, true);
			}
		});
	}
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		ui.global::<App>().on_export_favorites(move || {
			let Some(ui) = weak.upgrade() else { return };
			let Some(mut path) = inject::pick_save_fav() else { return };
			if path.extension().is_none() {
				path.set_extension("fav");
			}
			let mut st = state.borrow_mut();
			if path.exists() {
				let disp = path.display().to_string();
				show_classic_message(
					&ui,
					&mut st,
					"Confirm",
					format!("File '{disp}' already exists. Overwrite?"),
					true,
					PendingMessageAction::ConfirmExportOverwrite(path),
				);
			} else {
				st.pending_export_path = Some(path);
				ui.global::<App>().set_export_include_passwords(false);
				ui.global::<App>().set_modal_kind(7);
			}
		});
	}
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		ui.global::<App>().on_submit_export_favorites(move || {
			let Some(ui) = weak.upgrade() else { return };
			let include_pw = ui.global::<App>().get_export_include_passwords();
			let (path, bytes) = {
				let mut st = state.borrow_mut();
				let path = st.pending_export_path.take();
				let favs: Vec<SavedServer> = st.entries.iter().filter(|e| e.favorite).map(|e| e.saved.clone()).collect();
				(path, config::serialize_fav(&favs, include_pw))
			};
			ui.global::<App>().set_modal_kind(0);
			if let Some(path) = path {
				let _ = std::fs::write(path, bytes);
			}
		});
	}
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		ui.global::<App>().on_ack_message(move |accepted| {
			let Some(ui) = weak.upgrade() else { return };
			let action = std::mem::replace(&mut state.borrow_mut().pending_msg_action, PendingMessageAction::None);
			ui.global::<App>().set_modal_kind(0);
			match action {
				PendingMessageAction::None => {}
				PendingMessageAction::ConfirmExportOverwrite(path) => {
					if accepted {
						state.borrow_mut().pending_export_path = Some(path);
						ui.global::<App>().set_export_include_passwords(false);
						ui.global::<App>().set_modal_kind(7);
					}
				}
				PendingMessageAction::LocateClassicGame { target_id, password } => {
					if let Some(picked) = inject::pick_folder(true) {
						let mut st = state.borrow_mut();
						st.cfg.game = picked.to_string_lossy().into_owned();
						st.persist();
						sync_ui(&ui, &mut st);
					}
					let mut st = state.borrow_mut();
					let exe = config::game_exe_path(Path::new(st.cfg.game.trim()));
					if exe.is_file() {
						launch_with_password(&ui, &mut st, target_id, password);
						sync_ui(&ui, &mut st);
					} else {
						let shown_exe = if st.cfg.game.trim().is_empty() {
							"SanAndreas.exe".to_owned()
						} else {
							exe.display().to_string()
						};
						show_classic_message(
							&ui,
							&mut st,
							"Error",
							format!("GTA: San Andreas executable STILL not found.\n({shown_exe})\n\nAborting launch."),
							false,
							PendingMessageAction::None,
						);
					}
				}
			}
		});
	}
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		ui.global::<App>().on_select_theme(move |classic| {
			let Some(ui) = weak.upgrade() else { return };
			{
				let mut st = state.borrow_mut();
				st.cfg.servers = st.entries.iter().filter(|e| e.favorite).map(|e| e.saved.clone()).collect();
				st.cfg.set_theme(if classic { Theme::Classic } else { Theme::Modern });
				reset_modal_state(&mut st, &ui);
				st.persist();
				sync_ui(&ui, &mut st);
			}
			ui.window().set_size(slint::LogicalSize::new(
				if classic { 831.0 } else { 1040.0 },
				if classic { 566.0 } else { 660.0 },
			));
		});
	}
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		ui.global::<App>().on_close_modal(move || {
			if let Some(ui) = weak.upgrade() {
				let mut st = state.borrow_mut();
				reset_modal_state(&mut st, &ui);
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
				dispatch_queries(&ui, &state, vec![(id, true)], true);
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
				"HostName: {}\r\nAddress:  {}\r\nPlayers:  {}\r\nPing:     {}\r\nMode:     {}\r\nLanguage: {}",
				row.hostname, row.address, row.players_text, row.ping_text, e.gamemode, e.language
			));
		});
	}
	ui.global::<App>().on_copy_text(|txt| set_clipboard(&txt));
	{
		let weak = ui.as_weak();
		let state = Rc::clone(&state);
		ui.global::<App>().on_tab_changed(move |tab| {
			let Some(ui) = weak.upgrade() else { return };
			let load = {
				let mut st = state.borrow_mut();
				st.tab = tab;
				st.selected_id = None;
				set_status(&ui, "Ready", false);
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
			let classic = state.borrow().cfg.theme == Theme::Classic;
			if classic {
				// In SA-MP 0.3.7, Add to Favorites opens Add Server InputQuery pre-filled with host:port.
				ui.global::<App>().invoke_open_add_server();
				return;
			}
			let mut st = state.borrow_mut();
			let Some(src) = st.selected_id.and_then(|id| st.entries.iter().find(|e| e.id == id)).cloned() else { return };
			let address = src.saved.address();
			if st.entries.iter().any(|e| e.favorite && e.saved.address().eq_ignore_ascii_case(&address)) {
				set_status(&ui, "Server already saved", false);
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
			set_status(&ui, format!("Saved {address}"), false);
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
			// Skip polling and software redraws while the launcher is in the background or minimized (e.g. during gameplay).
			if !is_window_foreground(&ui) {
				return;
			}
			let target = {
				let st = state.borrow();
				if !st.launch.state().should_run_background_timers() {
					return;
				}
				st.selected_id.filter(|id| st.entries.iter().any(|e| e.id == *id && !e.querying))
			};
			if let Some(id) = target {
				dispatch_queries(&ui, &state, vec![(id, true)], false);
			}
		});
	}
	{
		let mut st = state.borrow_mut();
		if !st.launch.state().should_run_background_timers() {
			selection_timer.stop();
		}
		st.selection_timer = Some(selection_timer);
	}

	refresh_all_servers(&ui, &state);

	let result = ui.run().map_err(|e| e.to_string());
	watcher_shared.shutdown();
	result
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
				SavedServer { host: "127.0.0.1".into(), port: 7777, name: "Grove RP".into(), ..SavedServer::default() },
				SavedServer { host: "10.0.0.2".into(), port: 7778, name: "Las Venturas Drift".into(), ..SavedServer::default() },
			],
			..Config::default()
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

	#[test]
	fn watcher_shared_packs_and_unpacks_state_and_pid_atomically() {
		let shared = WatcherShared::new();
		assert_eq!(shared.load(), (LaunchState::Idle, None));

		let mut tracker = LaunchTracker::new();
		assert!(tracker.begin_launch());
		shared.sync_from(&tracker);
		assert_eq!(shared.load(), (LaunchState::Launching, None));

		tracker.attach_launched_pid(0x1234_5678);
		shared.sync_from(&tracker);
		assert_eq!(shared.load(), (LaunchState::Launching, Some(0x1234_5678)));

		tracker.attach_existing_running(u32::MAX);
		shared.sync_from(&tracker);
		assert_eq!(shared.load(), (LaunchState::Running, Some(u32::MAX)));
	}

	#[test]
	fn ping_path_handles_empty_single_flat_varying_and_extreme_samples() {
		assert_eq!(ping_path(&[]), (String::new(), 40));

		let (single, axis1) = ping_path(&[0]);
		assert!(!single.is_empty());
		assert!(axis1 >= 40);

		let (two, axis2) = ping_path(&[25, 25]);
		assert!(two.starts_with('M'));
		assert!(two.contains('L'));
		assert!(axis2 >= 25);

		let samples: Vec<u32> = (0..32).map(|i| i * 10).collect();
		let (many, axis_many) = ping_path(&samples);
		assert!(many.starts_with('M'));
		assert!(axis_many >= 310);

		let (extreme, axis_extreme) = ping_path(&[0, 9999]);
		assert!(!extreme.is_empty());
		assert!(axis_extreme >= 9999);
	}

	#[test]
	fn visible_indices_filters_tabs_checkboxes_and_all_sort_columns() {
		let mut st = AppState::from_config(Config::default());
		let mk = |id: i32, host: &str, name: &str, fav: bool, partner: bool, players: u16, max: u16, pw: bool, ping: Option<u32>, mode: &str, lang: &str| {
			let mut e = ServerEntry::from_saved(
				id,
				SavedServer { host: host.into(), port: 7777, name: name.into(), ..SavedServer::default() },
			);
			e.favorite = fav;
			e.partner = partner;
			e.online = ping.is_some();
			e.players = players;
			e.max_players = max;
			e.passworded = pw;
			e.ping_ms = ping;
			e.gamemode = mode.into();
			e.language = lang.into();
			e.refresh_sort_keys();
			e
		};
		st.entries = vec![
			mk(1, "1.1.1.1", "Bravo", true, false, 10, 10, false, Some(50), "RP", "EN"),
			mk(2, "2.2.2.2", "Alpha", false, false, 0, 50, true, Some(20), "DM", "DE"),
			mk(3, "3.3.3.3", "Charlie", false, true, 30, 100, false, Some(80), "Freeroam", "PT"),
			mk(4, "4.4.4.4", "Delta", false, true, 5, 50, false, None, "Race", "ES"),
		];

		// Tab 0 = favorites only
		st.tab = 0;
		assert_eq!(st.visible_indices(), vec![0]);

		// Tab 1 = internet (non-favorites)
		st.tab = 1;
		assert_eq!(st.visible_indices(), vec![1, 2, 3]);

		// Tab 2 = hosted (partners only)
		st.tab = 2;
		assert_eq!(st.visible_indices(), vec![2, 3]);

		// Checkboxes on tab 1
		st.tab = 1;
		st.filter_not_empty = true;
		assert_eq!(st.visible_indices(), vec![2, 3]);
		st.filter_not_empty = false;
		st.filter_no_password = true;
		assert_eq!(st.visible_indices(), vec![2, 3]);
		st.filter_no_password = false;

		// Not-full filter on tab 0 (entry 0 is 10/10 full)
		st.tab = 0;
		st.filter_not_full = true;
		assert!(st.visible_indices().is_empty());
		st.filter_not_full = false;

		// Sort columns on tab 1: col 1 (hostname), col 4 (gamemode), col 5 (language)
		st.tab = 1;
		st.toggle_sort(1); // asc: Alpha, Charlie, Delta
		assert_eq!(st.visible_indices(), vec![1, 2, 3]);
		st.toggle_sort(1); // desc: Delta, Charlie, Alpha
		assert_eq!(st.visible_indices(), vec![3, 2, 1]);

		st.toggle_sort(4); // asc: DM, Freeroam, Race
		assert_eq!(st.visible_indices(), vec![1, 2, 3]);

		st.toggle_sort(5); // asc: DE, ES, PT
		assert_eq!(st.visible_indices(), vec![1, 3, 2]);
	}

	#[test]
	fn apply_snapshot_handles_errors_and_ping_history_wraparound() {
		let cfg = Config {
			servers: vec![SavedServer { host: "127.0.0.1".into(), port: 7777, ..SavedServer::default() }],
			..Config::default()
		};
		let mut st = AppState::from_config(cfg);
		assert!(st.entries[0].display_hostname().starts_with("(Retrieving info...)"));

		for i in 0..(PING_HISTORY as u32 + 5) {
			st.apply_snapshot(
				1,
				false,
				Ok(QuerySnapshot {
					info: ServerInfo {
						passworded: false,
						players: 1,
						max_players: 10,
						hostname: "Test".into(),
						gamemode: "GM".into(),
						language: "EN".into(),
					},
					ping_ms: i,
					players: None,
					rules: Vec::new(),
				}),
			);
		}
		assert_eq!(st.entries[0].ping_history.len(), PING_HISTORY);
		assert_eq!(st.entries[0].ping_history.first().copied(), Some(5));
		assert_eq!(st.entries[0].ping_history.last().copied(), Some(PING_HISTORY as u32 + 4));

		// Error snapshot marks server offline and clears ping_ms
		st.apply_snapshot(1, false, Err("timeout".into()));
		assert!(!st.entries[0].online);
		assert_eq!(st.entries[0].ping_ms, None);
		assert!(st.entries[0].queried_once);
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
			} else {
				GlobalFree(mem);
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

#[cfg(windows)]
fn is_window_foreground(ui: &Launcher) -> bool {
	if !ui.window().is_visible() || ui.window().is_minimized() {
		return false;
	}
	use windows_sys::Win32::System::Threading::GetCurrentProcessId;
	use windows_sys::Win32::UI::WindowsAndMessaging::{GetForegroundWindow, GetWindowThreadProcessId, IsIconic};
	unsafe {
		let fg = GetForegroundWindow();
		if fg.is_null() || IsIconic(fg) != 0 {
			return false;
		}
		let mut pid = 0u32;
		GetWindowThreadProcessId(fg, &mut pid);
		pid == GetCurrentProcessId()
	}
}

#[cfg(not(windows))]
fn is_window_foreground(ui: &Launcher) -> bool {
	ui.window().is_visible() && !ui.window().is_minimized()
}

#[cfg(not(windows))]
fn open_url(_url: &str) {}
