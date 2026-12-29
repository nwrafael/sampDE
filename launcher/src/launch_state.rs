/// Single-instance launch state machine for `SanAndreas.exe`.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum LaunchState {
	#[default]
	Idle = 0,
	Launching = 1,
	Running = 2,
}

impl LaunchState {
	pub fn as_i32(self) -> i32 {
		self as i32
	}

	pub fn from_u8(raw: u8) -> Self {
		match raw {
			1 => Self::Launching,
			2 => Self::Running,
			_ => Self::Idle,
		}
	}

	/// Background UI polling timers (e.g. selected-server auto-refresh) only run while idle.
	pub fn should_run_background_timers(self) -> bool {
		self == Self::Idle
	}

	/// Active window-visibility polling (`EnumWindows`) is only needed during `Launching`.
	pub fn should_poll_game_window(self) -> bool {
		self == Self::Launching
	}

	pub fn from_preview_str(raw: &str) -> Option<Self> {
		match raw.trim().to_ascii_lowercase().as_str() {
			"idle" => Some(Self::Idle),
			"launching" => Some(Self::Launching),
			"running" => Some(Self::Running),
			_ => None,
		}
	}
}

/// Snapshot of OS process/window state polled on the background watcher thread.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct ProcessObservation {
	/// PID that `tracked_alive` / `tracked_window_visible` were sampled for, if any.
	pub observed_pid: Option<u32>,
	/// True if `tracked_pid` is still alive.
	pub tracked_alive: bool,
	/// True if `tracked_pid` owns a visible `sampde_loading` window or a substantial visible game window.
	pub tracked_window_visible: bool,
	/// PID of any running `SanAndreas.exe` process found via process snapshot.
	pub external_game_pid: Option<u32>,
}

/// State transition emitted by [`LaunchTracker::poll_update`].
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum LaunchTransition {
	/// Game loading screen or game window became visible (or an existing instance was detected).
	EnteredRunning,
	/// A running game instance exited cleanly back to `Idle`.
	ExitedToIdle,
	/// A newly launched process exited before its loading or game window ever appeared.
	EarlyExitToIdle,
}

/// Tracks whether `SanAndreas.exe` is idle, launching, or running.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct LaunchTracker {
	state: LaunchState,
	tracked_pid: Option<u32>,
}

impl LaunchTracker {
	pub fn new() -> Self {
		Self::default()
	}

	pub fn state(&self) -> LaunchState {
		self.state
	}

	pub fn tracked_pid(&self) -> Option<u32> {
		self.tracked_pid
	}

	pub fn can_launch(&self) -> bool {
		self.state == LaunchState::Idle
	}

	/// Forces a state for visual preview/testing.
	pub fn set_preview_state(&mut self, state: LaunchState) {
		self.state = state;
		self.tracked_pid = None;
	}

	/// Enters `Launching` if currently `Idle`. Returns `false` if already `Launching` or `Running`.
	pub fn begin_launch(&mut self) -> bool {
		if self.state != LaunchState::Idle {
			return false;
		}
		self.state = LaunchState::Launching;
		self.tracked_pid = None;
		true
	}

	/// Records the PID of the freshly spawned `SanAndreas.exe` process.
	pub fn attach_launched_pid(&mut self, pid: u32) {
		if self.state == LaunchState::Launching {
			self.tracked_pid = Some(pid);
		}
	}

	/// Attaches to an already-running external `SanAndreas.exe` discovered during launch.
	pub fn attach_existing_running(&mut self, pid: u32) {
		self.state = LaunchState::Running;
		self.tracked_pid = Some(pid);
	}

	/// Reverts to `Idle` when spawning/injecting fails before a process is running.
	pub fn launch_failed(&mut self) {
		self.state = LaunchState::Idle;
		self.tracked_pid = None;
	}

	/// Advances the state machine based on the latest background process/window observation.
	pub fn poll_update(&mut self, obs: ProcessObservation) -> Option<LaunchTransition> {
		match self.state {
			LaunchState::Idle => {
				if obs.observed_pid.is_some() {
					return None;
				}
				if let Some(pid) = obs.external_game_pid {
					self.state = LaunchState::Running;
					self.tracked_pid = Some(pid);
					return Some(LaunchTransition::EnteredRunning);
				}
				None
			}
			LaunchState::Launching => {
				// Still inside worker thread before `CreateProcessW` has returned a PID,
				// or a stale observation from a previously tracked PID arrived late.
				if self.tracked_pid.is_none() || obs.observed_pid != self.tracked_pid {
					return None;
				}
				if !obs.tracked_alive {
					if let Some(other_pid) = obs.external_game_pid {
						self.state = LaunchState::Running;
						self.tracked_pid = Some(other_pid);
						return Some(LaunchTransition::EnteredRunning);
					}
					self.state = LaunchState::Idle;
					self.tracked_pid = None;
					return Some(LaunchTransition::EarlyExitToIdle);
				}
				if obs.tracked_window_visible {
					self.state = LaunchState::Running;
					return Some(LaunchTransition::EnteredRunning);
				}
				None
			}
			LaunchState::Running => {
				if self.tracked_pid.is_some() && obs.observed_pid != self.tracked_pid {
					return None;
				}
				if obs.tracked_alive {
					return None;
				}
				if let Some(other_pid) = obs.external_game_pid {
					self.tracked_pid = Some(other_pid);
					return None;
				}
				self.state = LaunchState::Idle;
				self.tracked_pid = None;
				Some(LaunchTransition::ExitedToIdle)
			}
		}
	}
}

#[cfg(test)]
mod tests {
	use super::*;

	#[test]
	fn full_lifecycle_idle_launching_running_idle() {
		let mut tracker = LaunchTracker::new();
		assert_eq!(tracker.state(), LaunchState::Idle);
		assert!(tracker.can_launch());
		assert_eq!(tracker.tracked_pid(), None);

		// User clicks Connect -> enters Launching.
		assert!(tracker.begin_launch());
		assert_eq!(tracker.state(), LaunchState::Launching);
		assert!(!tracker.can_launch());

		// Polls before PID is attached must not prematurely exit Launching.
		assert_eq!(tracker.poll_update(ProcessObservation::default()), None);
		assert_eq!(tracker.state(), LaunchState::Launching);

		// Process spawned; alive but no visible loading/game window yet -> stays Launching.
		tracker.attach_launched_pid(4242);
		assert_eq!(tracker.tracked_pid(), Some(4242));
		assert_eq!(
			tracker.poll_update(ProcessObservation {
				observed_pid: Some(4242),
				tracked_alive: true,
				tracked_window_visible: false,
				external_game_pid: Some(4242),
			}),
			None
		);
		assert_eq!(tracker.state(), LaunchState::Launching);

		// Loading window / game window becomes visible -> transitions to Running.
		assert_eq!(
			tracker.poll_update(ProcessObservation {
				observed_pid: Some(4242),
				tracked_alive: true,
				tracked_window_visible: true,
				external_game_pid: Some(4242),
			}),
			Some(LaunchTransition::EnteredRunning)
		);
		assert_eq!(tracker.state(), LaunchState::Running);
		assert!(!tracker.can_launch());

		// Stays Running while alive (even if loading window closes and game is minimized).
		assert_eq!(
			tracker.poll_update(ProcessObservation {
				observed_pid: Some(4242),
				tracked_alive: true,
				tracked_window_visible: false,
				external_game_pid: Some(4242),
			}),
			None
		);
		assert_eq!(tracker.state(), LaunchState::Running);

		// Process exits -> smoothly returns to Idle.
		assert_eq!(
			tracker.poll_update(ProcessObservation {
				observed_pid: Some(4242),
				tracked_alive: false,
				tracked_window_visible: false,
				external_game_pid: None,
			}),
			Some(LaunchTransition::ExitedToIdle)
		);
		assert_eq!(tracker.state(), LaunchState::Idle);
		assert!(tracker.can_launch());
		assert_eq!(tracker.tracked_pid(), None);
	}

	#[test]
	fn rejects_duplicate_launch_in_launching_and_running() {
		let mut tracker = LaunchTracker::new();
		assert!(tracker.begin_launch());
		// Second launch attempt while Launching is rejected.
		assert!(!tracker.begin_launch());

		tracker.attach_launched_pid(1001);
		assert_eq!(
			tracker.poll_update(ProcessObservation {
				observed_pid: Some(1001),
				tracked_alive: true,
				tracked_window_visible: true,
				external_game_pid: Some(1001),
			}),
			Some(LaunchTransition::EnteredRunning)
		);
		// Launch attempt while Running is rejected.
		assert!(!tracker.begin_launch());
		assert!(!tracker.can_launch());
	}

	#[test]
	fn detects_external_running_game_on_startup_or_runtime() {
		let mut tracker = LaunchTracker::new();
		assert_eq!(
			tracker.poll_update(ProcessObservation {
				observed_pid: None,
				tracked_alive: false,
				tracked_window_visible: false,
				external_game_pid: Some(7777),
			}),
			Some(LaunchTransition::EnteredRunning)
		);
		assert_eq!(tracker.state(), LaunchState::Running);
		assert_eq!(tracker.tracked_pid(), Some(7777));
		assert!(!tracker.can_launch());

		// Remains Running while external PID is alive.
		assert_eq!(
			tracker.poll_update(ProcessObservation {
				observed_pid: Some(7777),
				tracked_alive: true,
				tracked_window_visible: false,
				external_game_pid: Some(7777),
			}),
			None
		);

		// Exits back to Idle when external game closes.
		assert_eq!(
			tracker.poll_update(ProcessObservation {
				observed_pid: Some(7777),
				tracked_alive: false,
				tracked_window_visible: false,
				external_game_pid: None,
			}),
			Some(LaunchTransition::ExitedToIdle)
		);
		assert_eq!(tracker.state(), LaunchState::Idle);
		assert!(tracker.can_launch());
	}

	#[test]
	fn reverts_to_idle_on_early_process_exit_or_launch_error() {
		let mut tracker = LaunchTracker::new();
		assert!(tracker.begin_launch());
		tracker.launch_failed();
		assert_eq!(tracker.state(), LaunchState::Idle);
		assert!(tracker.can_launch());

		// Spawn succeeds, but game crashes before any window appears.
		assert!(tracker.begin_launch());
		tracker.attach_launched_pid(5555);
		assert_eq!(
			tracker.poll_update(ProcessObservation {
				observed_pid: Some(5555),
				tracked_alive: false,
				tracked_window_visible: false,
				external_game_pid: None,
			}),
			Some(LaunchTransition::EarlyExitToIdle)
		);
		assert_eq!(tracker.state(), LaunchState::Idle);
		assert_eq!(tracker.tracked_pid(), None);
		assert!(tracker.can_launch());
	}

	#[test]
	fn handles_pid_handoff_without_flapping_to_idle() {
		let mut tracker = LaunchTracker::new();
		tracker.attach_existing_running(100);
		// Original PID exits, but another SanAndreas.exe PID is still present.
		assert_eq!(
			tracker.poll_update(ProcessObservation {
				observed_pid: Some(100),
				tracked_alive: false,
				tracked_window_visible: false,
				external_game_pid: Some(200),
			}),
			None
		);
		assert_eq!(tracker.state(), LaunchState::Running);
		assert_eq!(tracker.tracked_pid(), Some(200));
	}

	#[test]
	fn ignores_stale_pid_observations_in_launching_running_and_idle() {
		let mut tracker = LaunchTracker::new();
		assert!(tracker.begin_launch());
		tracker.attach_launched_pid(2000);

		// Stale exit event from previous PID 1000 must NOT abort new launch of PID 2000.
		assert_eq!(
			tracker.poll_update(ProcessObservation {
				observed_pid: Some(1000),
				tracked_alive: false,
				tracked_window_visible: false,
				external_game_pid: None,
			}),
			None
		);
		assert_eq!(tracker.state(), LaunchState::Launching);
		assert_eq!(tracker.tracked_pid(), Some(2000));

		// Transition PID 2000 to Running.
		assert_eq!(
			tracker.poll_update(ProcessObservation {
				observed_pid: Some(2000),
				tracked_alive: true,
				tracked_window_visible: true,
				external_game_pid: Some(2000),
			}),
			Some(LaunchTransition::EnteredRunning)
		);

		// Stale exit event from PID 1000 while Running PID 2000 must be ignored.
		assert_eq!(
			tracker.poll_update(ProcessObservation {
				observed_pid: Some(1000),
				tracked_alive: false,
				tracked_window_visible: false,
				external_game_pid: None,
			}),
			None
		);
		assert_eq!(tracker.state(), LaunchState::Running);
		assert_eq!(tracker.tracked_pid(), Some(2000));

		// Exit PID 2000 -> Idle, then stale tagged observation in Idle is ignored.
		assert_eq!(
			tracker.poll_update(ProcessObservation {
				observed_pid: Some(2000),
				tracked_alive: false,
				tracked_window_visible: false,
				external_game_pid: None,
			}),
			Some(LaunchTransition::ExitedToIdle)
		);
		assert_eq!(
			tracker.poll_update(ProcessObservation {
				observed_pid: Some(2000),
				tracked_alive: false,
				tracked_window_visible: false,
				external_game_pid: Some(2000),
			}),
			None
		);
		assert_eq!(tracker.state(), LaunchState::Idle);
	}

	#[test]
	fn parses_preview_states() {
		assert_eq!(LaunchState::from_preview_str("idle"), Some(LaunchState::Idle));
		assert_eq!(LaunchState::from_preview_str("Launching"), Some(LaunchState::Launching));
		assert_eq!(LaunchState::from_preview_str(" RUNNING "), Some(LaunchState::Running));
		assert_eq!(LaunchState::from_preview_str("unknown"), None);
		assert_eq!(LaunchState::Idle.as_i32(), 0);
		assert_eq!(LaunchState::Launching.as_i32(), 1);
		assert_eq!(LaunchState::Running.as_i32(), 2);
	}

	#[test]
	fn pauses_background_timers_and_window_polling_outside_active_phases() {
		let mut tracker = LaunchTracker::new();
		assert!(tracker.state().should_run_background_timers());
		assert!(!tracker.state().should_poll_game_window());

		assert!(tracker.begin_launch());
		assert!(!tracker.state().should_run_background_timers());
		assert!(tracker.state().should_poll_game_window());

		tracker.attach_launched_pid(9001);
		assert_eq!(
			tracker.poll_update(ProcessObservation {
				observed_pid: Some(9001),
				tracked_alive: true,
				tracked_window_visible: true,
				external_game_pid: Some(9001),
			}),
			Some(LaunchTransition::EnteredRunning)
		);
		assert!(!tracker.state().should_run_background_timers());
		assert!(!tracker.state().should_poll_game_window());

		assert_eq!(
			tracker.poll_update(ProcessObservation {
				observed_pid: Some(9001),
				tracked_alive: false,
				tracked_window_visible: false,
				external_game_pid: None,
			}),
			Some(LaunchTransition::ExitedToIdle)
		);
		assert!(tracker.state().should_run_background_timers());
		assert!(!tracker.state().should_poll_game_window());
	}
}
