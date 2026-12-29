const RDW_INVALIDATE_FLAG: u32 = 0x0001;
const RDW_INTERNALPAINT_FLAG: u32 = 0x0002;
const RDW_VALIDATE_FLAG: u32 = 0x0008;

/// Translate `RedrawWindow` flags under Wine/Proton to avoid a `wineserver` `queue->paint_count`
/// leak on `RDW_INTERNALPAINT`. Returns `None` when the call should be dropped as a no-op.
pub(crate) fn translate_wine_redraw_flags(flags: u32, is_event_target: bool) -> Option<u32> {
	if (flags & RDW_INTERNALPAINT_FLAG) == 0 {
		return Some(flags);
	}
	if flags == RDW_INTERNALPAINT_FLAG && is_event_target {
		return None;
	}
	let mut next = flags & !RDW_INTERNALPAINT_FLAG;
	if (next & RDW_VALIDATE_FLAG) == 0 {
		next |= RDW_INVALIDATE_FLAG;
	}
	Some(next)
}

/// Zero-allocation case-insensitive comparison of a UTF-16 slice against an ASCII pattern.
#[cfg_attr(not(windows), allow(dead_code))]
pub(crate) fn eq_ignore_ascii_case_u16(wide: &[u16], ascii: &str) -> bool {
	wide.len() == ascii.len()
		&& wide
			.iter()
			.zip(ascii.bytes())
			.all(|(&w, b)| w <= 0x7f && (w as u8).eq_ignore_ascii_case(&b))
}

/// Zero-allocation exact comparison of a UTF-16 slice against an ASCII pattern.
#[cfg_attr(not(windows), allow(dead_code))]
pub(crate) fn eq_exact_ascii_u16(wide: &[u16], ascii: &str) -> bool {
	wide.len() == ascii.len() && wide.iter().zip(ascii.bytes()).all(|(&w, b)| w == b as u16)
}

#[cfg_attr(not(windows), allow(dead_code))]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ProcessWaitOutcome {
	/// The target process exited.
	Exited,
	/// Interrupted by `WakeSignal::wake()` (state change or shutdown).
	Woken,
	/// Could not open the process handle (already exited or inaccessible).
	OpenFailed,
}

#[cfg(windows)]
mod imp {
	use std::ffi::{CStr, OsStr, OsString};
	use std::os::windows::ffi::{OsStrExt, OsStringExt};
	use std::path::{Path, PathBuf};
	use std::ptr::{null, null_mut};
	use std::sync::atomic::{AtomicUsize, Ordering};
	use std::time::Duration;

	use super::ProcessWaitOutcome;

	use windows_sys::Win32::Foundation::{
		CloseHandle, HANDLE, HWND, INVALID_HANDLE_VALUE, LPARAM, MAX_PATH, RECT, WAIT_OBJECT_0, WAIT_TIMEOUT,
	};
	use windows_sys::Win32::Graphics::Gdi::HRGN;
	use windows_sys::Win32::System::Com::{COINIT_APARTMENTTHREADED, CoInitializeEx, CoTaskMemFree, CoUninitialize};
	use windows_sys::Win32::System::Diagnostics::Debug::WriteProcessMemory;
	use windows_sys::Win32::System::Diagnostics::ToolHelp::{
		CreateToolhelp32Snapshot, MODULEENTRY32W, Module32FirstW, Module32NextW, PROCESSENTRY32W, Process32FirstW,
		Process32NextW, TH32CS_SNAPMODULE, TH32CS_SNAPPROCESS,
	};
	use windows_sys::Win32::System::LibraryLoader::{GetModuleHandleW, GetProcAddress};
	use windows_sys::Win32::System::Memory::{
		MEM_COMMIT, MEM_RELEASE, MEM_RESERVE, PAGE_READWRITE, VirtualAllocEx, VirtualFreeEx, VirtualProtect,
	};
	use windows_sys::Win32::System::Threading::{
		CREATE_SUSPENDED, CreateEventW, CreateProcessW, CreateRemoteThread, GetExitCodeThread, INFINITE, OpenProcess,
		PROCESS_INFORMATION, PROCESS_QUERY_LIMITED_INFORMATION, PROCESS_SYNCHRONIZE, ResumeThread, STARTUPINFOW,
		SetEvent, TerminateProcess, WaitForMultipleObjects, WaitForSingleObject,
	};
	use windows_sys::Win32::UI::Controls::Dialogs::{
		GetOpenFileNameW, GetSaveFileNameW, OFN_FILEMUSTEXIST, OFN_HIDEREADONLY, OFN_NOCHANGEDIR, OFN_PATHMUSTEXIST, OPENFILENAMEW,
	};
	use windows_sys::Win32::UI::Shell::{BIF_NEWDIALOGSTYLE, BIF_RETURNONLYFSDIRS, BROWSEINFOW, SHBrowseForFolderW, SHGetPathFromIDListW};
	use windows_sys::Win32::UI::WindowsAndMessaging::{
		EnumWindows, GetClassNameW, GetClientRect, GetWindowRect, GetWindowThreadProcessId, IsWindowVisible,
		MB_ICONERROR, MessageBoxW,
	};

	type RedrawWindowFn = unsafe extern "system" fn(HWND, *const RECT, HRGN, u32) -> i32;

	static ORIG_REDRAW_WINDOW: AtomicUsize = AtomicUsize::new(0);
	static EVENT_TARGET_HWND: AtomicUsize = AtomicUsize::new(0);

	fn is_wine() -> bool {
		unsafe {
			let ntdll = GetModuleHandleW(wide(OsStr::new("ntdll.dll")).as_ptr());
			!ntdll.is_null() && GetProcAddress(ntdll, c"wine_get_version".as_ptr().cast()).is_some()
		}
	}

	unsafe fn is_winit_event_target(hwnd: HWND) -> bool {
		if hwnd.is_null() {
			return false;
		}
		let raw = hwnd as usize;
		let cached = EVENT_TARGET_HWND.load(Ordering::Relaxed);
		if cached != 0 && cached == raw {
			return true;
		}
		let mut cls_buf = [0u16; 64];
		let len = unsafe { GetClassNameW(hwnd, cls_buf.as_mut_ptr(), cls_buf.len() as i32) };
		if len > 0 && super::eq_exact_ascii_u16(&cls_buf[..len as usize], "Winit Thread Event Target") {
			EVENT_TARGET_HWND.store(raw, Ordering::Relaxed);
			return true;
		}
		false
	}

	unsafe extern "system" fn wine_redraw_window_hook(
		hwnd: HWND,
		lprc_update: *const RECT,
		hrgn_update: HRGN,
		flags: u32,
	) -> i32 {
		// Wine/Proton leaks `queue->paint_count` whenever `RedrawWindow(..., RDW_INTERNALPAINT)`
		// is serviced by `WM_PAINT` + `DefWindowProcW`, leaving `QS_PAINT` (0x20) permanently set
		// in `wake_bits` and causing winit's `MsgWaitForMultipleObjectsEx` loop to spin at ~35 kHz.
		let is_target = (flags & super::RDW_INTERNALPAINT_FLAG) != 0 && unsafe { is_winit_event_target(hwnd) };
		let Some(next_flags) = super::translate_wine_redraw_flags(flags, is_target) else {
			return 1;
		};
		let orig = ORIG_REDRAW_WINDOW.load(Ordering::Acquire);
		if orig == 0 {
			return 0;
		}
		let func: RedrawWindowFn = unsafe { std::mem::transmute(orig) };
		unsafe { func(hwnd, lprc_update, hrgn_update, next_flags) }
	}

	/// Patch this executable's `user32.dll!RedrawWindow` IAT entry under Wine/Proton to avoid a
	/// `wineserver` `queue->paint_count` leak triggered by winit 0.30's `RDW_INTERNALPAINT` calls.
	/// Safe no-op on native Windows and idempotent if called multiple times.
	pub fn install_wine_event_loop_fix() {
		if !is_wine() || ORIG_REDRAW_WINDOW.load(Ordering::Acquire) != 0 {
			return;
		}
		unsafe {
			let user32 = GetModuleHandleW(wide(OsStr::new("user32.dll")).as_ptr());
			if user32.is_null() {
				return;
			}
			let Some(orig_proc) = GetProcAddress(user32, c"RedrawWindow".as_ptr().cast()) else {
				return;
			};
			let orig_addr = orig_proc as usize;

			let base = GetModuleHandleW(null()) as *const u8;
			if base.is_null() {
				return;
			}
			if (base as *const u16).read_unaligned() != 0x5A4D {
				return;
			}
			let e_lfanew = (base.add(0x3C) as *const u32).read_unaligned() as usize;
			let nt = base.add(e_lfanew);
			if (nt as *const u32).read_unaligned() != 0x0000_4550 {
				return;
			}
			let opt = nt.add(24);
			// PE32+ (x86_64) magic is 0x020B; DataDirectory[1] (Import Table) starts at opt + 120.
			if (opt as *const u16).read_unaligned() != 0x020B {
				return;
			}
			let import_rva = (opt.add(120) as *const u32).read_unaligned() as usize;
			if import_rva == 0 {
				return;
			}

			let mut desc = base.add(import_rva);
			loop {
				let orig_first_thunk = (desc as *const u32).read_unaligned() as usize;
				let name_rva = (desc.add(12) as *const u32).read_unaligned() as usize;
				let first_thunk = (desc.add(16) as *const u32).read_unaligned() as usize;
				if name_rva == 0 && first_thunk == 0 {
					break;
				}
				if name_rva != 0 && first_thunk != 0 {
					let dll_name = CStr::from_ptr(base.add(name_rva).cast()).to_string_lossy();
					if dll_name.eq_ignore_ascii_case("user32.dll") {
						let mut iat = base.add(first_thunk) as *mut usize;
						let mut ilt = if orig_first_thunk != 0 {
							base.add(orig_first_thunk) as *const u64
						} else {
							null()
						};
						while *iat != 0 {
							let mut matched = *iat == orig_addr;
							if !matched && !ilt.is_null() {
								let entry = *ilt;
								if entry != 0 && (entry & (1u64 << 63)) == 0 {
									let name_ptr = base.add((entry as usize) + 2);
									if CStr::from_ptr(name_ptr.cast()).to_bytes() == b"RedrawWindow" {
										matched = true;
									}
								}
							}
							if matched {
								let mut old_prot = 0u32;
								if VirtualProtect(
									iat.cast(),
									std::mem::size_of::<usize>(),
									PAGE_READWRITE,
									&mut old_prot,
								) != 0
								{
									ORIG_REDRAW_WINDOW.store(*iat, Ordering::Release);
									*iat = wine_redraw_window_hook as *const () as usize;
									let mut _unused = 0u32;
									VirtualProtect(
										iat.cast(),
										std::mem::size_of::<usize>(),
										old_prot,
										&mut _unused,
									);
								}
								return;
							}
							iat = iat.add(1);
							if !ilt.is_null() {
								ilt = ilt.add(1);
							}
						}
					}
				}
				desc = desc.add(20);
			}
		}
	}

	/// Kernel event used by the background game watcher to sleep with 0% CPU and wake immediately
	/// on launcher state changes or shutdown.
	#[derive(Debug)]
	pub struct WakeSignal {
		handle: HANDLE,
	}

	// Win32 event handles are thread-safe kernel objects.
	unsafe impl Send for WakeSignal {}
	unsafe impl Sync for WakeSignal {}

	impl WakeSignal {
		pub fn new() -> Self {
			let handle = unsafe { CreateEventW(null(), 0, 0, null()) };
			Self { handle }
		}

		pub fn wake(&self) {
			if !self.handle.is_null() {
				unsafe {
					SetEvent(self.handle);
				}
			}
		}

		pub fn wait_timeout(&self, timeout: Duration) {
			if self.handle.is_null() {
				std::thread::sleep(timeout);
				return;
			}
			let ms = timeout.as_millis().min(u32::MAX as u128) as u32;
			unsafe {
				WaitForSingleObject(self.handle, ms);
			}
		}

		/// Blocks in the kernel until either `pid` exits or `wake()` is signaled (0% CPU).
		pub fn wait_process_exit(&self, pid: u32) -> ProcessWaitOutcome {
			unsafe {
				let proc = OpenProcess(PROCESS_SYNCHRONIZE, 0, pid);
				if proc.is_null() {
					return ProcessWaitOutcome::OpenFailed;
				}
				let outcome = if self.handle.is_null() {
					match WaitForSingleObject(proc, INFINITE) {
						WAIT_OBJECT_0 => ProcessWaitOutcome::Exited,
						_ => ProcessWaitOutcome::OpenFailed,
					}
				} else {
					let handles = [proc, self.handle];
					match WaitForMultipleObjects(2, handles.as_ptr(), 0, INFINITE) {
						WAIT_OBJECT_0 => ProcessWaitOutcome::Exited,
						x if x == WAIT_OBJECT_0 + 1 => ProcessWaitOutcome::Woken,
						_ => ProcessWaitOutcome::OpenFailed,
					}
				};
				CloseHandle(proc);
				outcome
			}
		}
	}

	impl Drop for WakeSignal {
		fn drop(&mut self) {
			if !self.handle.is_null() {
				unsafe {
					CloseHandle(self.handle);
				}
			}
		}
	}

	pub fn message_box(text: &str) {
		let text = wide(OsStr::new(text));
		let title = wide(OsStr::new("sampDE"));
		unsafe { MessageBoxW(null_mut(), text.as_ptr(), title.as_ptr(), MB_ICONERROR) };
	}

	pub fn pick_folder(classic: bool) -> Option<PathBuf> {
		if let Some(p) = std::env::var_os("SAMPDE_PICK_FOLDER").filter(|s| !s.is_empty()) {
			return Some(PathBuf::from(p));
		}
		let prompt = if classic {
			"Please locate your GTA: San Andreas installation..."
		} else {
			"Select GTA: San Andreas - The Definitive Edition folder"
		};
		let title = wide(OsStr::new(prompt));
		let mut display = [0u16; MAX_PATH as usize];
		unsafe {
			let hr = CoInitializeEx(null(), COINIT_APARTMENTTHREADED as u32);
			let mut bi: BROWSEINFOW = std::mem::zeroed();
			bi.pszDisplayName = display.as_mut_ptr();
			bi.lpszTitle = title.as_ptr();
			bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
			let pidl = SHBrowseForFolderW(&bi);
			let out = if !pidl.is_null() {
				let mut path_buf = [0u16; 1024];
				let ok = SHGetPathFromIDListW(pidl, path_buf.as_mut_ptr());
				CoTaskMemFree(pidl.cast());
				if ok != 0 {
					let len = path_buf.iter().position(|&c| c == 0).unwrap_or(path_buf.len());
					Some(PathBuf::from(OsString::from_wide(&path_buf[..len])))
				} else {
					None
				}
			} else {
				None
			};
			if hr >= 0 {
				CoUninitialize();
			}
			out
		}
	}

	pub fn pick_open_fav() -> Option<PathBuf> {
		if let Some(p) = std::env::var_os("SAMPDE_FAV_OPEN").filter(|s| !s.is_empty()) {
			return Some(PathBuf::from(p));
		}
		fav_file_dialog(false)
	}

	pub fn pick_save_fav() -> Option<PathBuf> {
		if let Some(p) = std::env::var_os("SAMPDE_FAV_SAVE").filter(|s| !s.is_empty()) {
			return Some(PathBuf::from(p));
		}
		fav_file_dialog(true)
	}

	fn fav_file_dialog(save: bool) -> Option<PathBuf> {
		let filter: Vec<u16> = "SA-MP Favorites List (*.fav)\0*.fav\0\0".encode_utf16().collect();
		let def_ext = wide(OsStr::new("fav"));
		let title = wide(OsStr::new(if save { "Export Favorites" } else { "Import Favorites" }));
		let mut file_buf = [0u16; 1024];
		unsafe {
			let mut ofn: OPENFILENAMEW = std::mem::zeroed();
			ofn.lStructSize = size_of::<OPENFILENAMEW>() as u32;
			ofn.lpstrFilter = filter.as_ptr();
			ofn.lpstrFile = file_buf.as_mut_ptr();
			ofn.nMaxFile = file_buf.len() as u32;
			ofn.lpstrTitle = title.as_ptr();
			ofn.lpstrDefExt = def_ext.as_ptr();
			ofn.Flags = OFN_HIDEREADONLY | OFN_NOCHANGEDIR | if save { OFN_PATHMUSTEXIST } else { OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST };
			let ok = if save { GetSaveFileNameW(&mut ofn) } else { GetOpenFileNameW(&mut ofn) };
			if ok != 0 {
				let len = file_buf.iter().position(|&c| c == 0).unwrap_or(file_buf.len());
				Some(PathBuf::from(OsString::from_wide(&file_buf[..len])))
			} else {
				None
			}
		}
	}

	pub(super) fn wide(s: &OsStr) -> Vec<u16> {
		s.encode_wide().chain(Some(0)).collect()
	}

	/// Starts `exe` suspended, loads `dll` into it, then lets it run (same flow as the original SA-MP launcher).
	/// Returns the spawned process ID on success.
	pub fn launch(exe: &Path, args: &str, dll: &Path) -> Result<u32, String> {
		let app = wide(exe.as_os_str());
		let mut cmd = wide(OsStr::new(&format!("\"{}\" {args}", exe.display())));
		let dir = exe.parent().map(|d| wide(d.as_os_str()));
		let dll_w = wide(dll.as_os_str());

		unsafe {
			let si = STARTUPINFOW { cb: size_of::<STARTUPINFOW>() as u32, ..std::mem::zeroed() };
			let mut pi: PROCESS_INFORMATION = std::mem::zeroed();
			let ok = CreateProcessW(
				app.as_ptr(),
				cmd.as_mut_ptr(),
				null(),
				null(),
				0,
				CREATE_SUSPENDED,
				null(),
				dir.as_ref().map_or(null(), |d| d.as_ptr()),
				&si,
				&mut pi,
			);
			if ok == 0 {
				return Err(format!("cannot start {}: {}", exe.display(), std::io::Error::last_os_error()));
			}

			let pid = pi.dwProcessId;
			let dll_name = dll.file_name().and_then(|n| n.to_str()).unwrap_or("sampde.dll");
			let result = load_library(pi.hProcess, pid, &dll_w, dll_name);
			if result.is_ok() {
				ResumeThread(pi.hThread);
			} else {
				TerminateProcess(pi.hProcess, 1);
			}
			CloseHandle(pi.hThread);
			CloseHandle(pi.hProcess);
			result.map(|()| pid)
		}
	}

	/// Finds a running `SanAndreas.exe` process via a Win32 ToolHelp snapshot.
	pub fn find_game_process() -> Option<u32> {
		unsafe {
			let snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
			if snap.is_null() || snap == INVALID_HANDLE_VALUE {
				return None;
			}
			let mut entry: PROCESSENTRY32W = std::mem::zeroed();
			entry.dwSize = size_of::<PROCESSENTRY32W>() as u32;
			let mut found = None;
			if Process32FirstW(snap, &mut entry) != 0 {
				loop {
					let len = entry.szExeFile.iter().position(|&c| c == 0).unwrap_or(entry.szExeFile.len());
					if super::eq_ignore_ascii_case_u16(&entry.szExeFile[..len], "SanAndreas.exe") {
						found = Some(entry.th32ProcessID);
						break;
					}
					if Process32NextW(snap, &mut entry) == 0 {
						break;
					}
				}
			}
			CloseHandle(snap);
			found
		}
	}

	/// Returns true if the process with `pid` is still alive.
	pub fn is_process_alive(pid: u32) -> bool {
		unsafe {
			let handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_SYNCHRONIZE, 0, pid);
			if handle.is_null() {
				return false;
			}
			let alive = WaitForSingleObject(handle, 0) == WAIT_TIMEOUT;
			CloseHandle(handle);
			alive
		}
	}

	/// Returns true if `pid` owns a visible `sampde_loading` window or a substantial visible game window.
	pub fn has_visible_game_window(pid: u32) -> bool {
		struct SearchCtx {
			pid: u32,
			found: bool,
		}

		unsafe extern "system" fn enum_proc(hwnd: HWND, lparam: LPARAM) -> i32 {
			let ctx = unsafe { &mut *(lparam as *mut SearchCtx) };
			let mut wpid = 0u32;
			unsafe { GetWindowThreadProcessId(hwnd, &mut wpid) };
			if wpid != ctx.pid {
				return 1;
			}
			if unsafe { IsWindowVisible(hwnd) } == 0 {
				return 1;
			}
			let mut rect: RECT = unsafe { std::mem::zeroed() };
			if unsafe { GetWindowRect(hwnd, &mut rect) } == 0 {
				return 1;
			}
			let w = rect.right - rect.left;
			let h = rect.bottom - rect.top;
			if w <= 0 || h <= 0 {
				return 1;
			}

			let mut cls_buf = [0u16; 128];
			let cls_len = unsafe { GetClassNameW(hwnd, cls_buf.as_mut_ptr(), cls_buf.len() as i32) };
			if cls_len > 0 {
				let cls = &cls_buf[..cls_len as usize];
				if super::eq_ignore_ascii_case_u16(cls, "sampde_loading") {
					ctx.found = true;
					return 0;
				}
				if super::eq_ignore_ascii_case_u16(cls, "UnrealWindow") && w >= 200 && h >= 150 {
					ctx.found = true;
					return 0;
				}
			}

			let mut client: RECT = unsafe { std::mem::zeroed() };
			if unsafe { GetClientRect(hwnd, &mut client) } != 0 && client.right >= 320 && client.bottom >= 240 {
				ctx.found = true;
				return 0;
			}

			1
		}

		let mut ctx = SearchCtx { pid, found: false };
		unsafe {
			EnumWindows(Some(enum_proc), (&mut ctx as *mut SearchCtx) as LPARAM);
		}
		ctx.found
	}

	unsafe fn is_module_loaded(pid: u32, module_name: &str) -> bool {
		unsafe {
			let snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, pid);
			if snap.is_null() || snap == INVALID_HANDLE_VALUE {
				return false;
			}
			let mut entry: MODULEENTRY32W = std::mem::zeroed();
			entry.dwSize = size_of::<MODULEENTRY32W>() as u32;
			let mut found = false;
			if Module32FirstW(snap, &mut entry) != 0 {
				loop {
					let len = entry.szModule.iter().position(|&c| c == 0).unwrap_or(entry.szModule.len());
					if super::eq_ignore_ascii_case_u16(&entry.szModule[..len], module_name) {
						found = true;
						break;
					}
					if Module32NextW(snap, &mut entry) == 0 {
						break;
					}
				}
			}
			CloseHandle(snap);
			found
		}
	}

	unsafe fn load_library(process: HANDLE, pid: u32, dll: &[u16], dll_name: &str) -> Result<(), String> {
		unsafe {
			let size = dll.len() * 2;
			let remote = VirtualAllocEx(process, null(), size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
			if remote.is_null() {
				return Err(format!("VirtualAllocEx: {}", std::io::Error::last_os_error()));
			}
			let mut safe_to_free = true;
			let result = (|| {
				if WriteProcessMemory(process, remote, dll.as_ptr().cast(), size, std::ptr::null_mut()) == 0 {
					return Err(format!("WriteProcessMemory: {}", std::io::Error::last_os_error()));
				}
				let kernel32 = GetModuleHandleW(wide(OsStr::new("kernel32.dll")).as_ptr());
				let load = GetProcAddress(kernel32, c"LoadLibraryW".as_ptr().cast()).ok_or("LoadLibraryW not found")?;
				let thread = CreateRemoteThread(process, null(), 0, Some(std::mem::transmute(load)), remote, 0, std::ptr::null_mut());
				if thread.is_null() {
					return Err(format!("CreateRemoteThread: {}", std::io::Error::last_os_error()));
				}
				let waited = WaitForSingleObject(thread, 30_000);
				safe_to_free = waited == WAIT_OBJECT_0;
				let mut module = 0u32;
				if waited == WAIT_OBJECT_0 {
					GetExitCodeThread(thread, &mut module);
				}
				CloseHandle(thread);
				match (waited, module) {
					(WAIT_OBJECT_0, 0) => {
						// On x64 Windows, GetExitCodeThread truncates the 64-bit HMODULE to its low 32 bits;
						// verify via TH32CS_SNAPMODULE before concluding LoadLibraryW failed.
						if is_module_loaded(pid, dll_name) {
							Ok(())
						} else {
							Err("LoadLibraryW failed in the game process".into())
						}
					}
					(WAIT_OBJECT_0, _) => Ok(()),
					_ => Err("timed out loading sampde.dll".into()),
				}
			})();
			if safe_to_free {
				VirtualFreeEx(process, remote, 0, MEM_RELEASE);
			}
			result
		}
	}
}

#[cfg(not(windows))]
mod imp {
	use std::path::{Path, PathBuf};
	use std::sync::{Condvar, Mutex};
	use std::time::Duration;

	use super::ProcessWaitOutcome;

	pub fn install_wine_event_loop_fix() {}

	#[derive(Debug)]
	pub struct WakeSignal {
		lock: Mutex<bool>,
		cvar: Condvar,
	}

	impl WakeSignal {
		pub fn new() -> Self {
			Self { lock: Mutex::new(false), cvar: Condvar::new() }
		}

		pub fn wake(&self) {
			if let Ok(mut pending) = self.lock.lock() {
				*pending = true;
				self.cvar.notify_all();
			}
		}

		pub fn wait_timeout(&self, timeout: Duration) {
			if let Ok(mut pending) = self.lock.lock() {
				if *pending {
					*pending = false;
					return;
				}
				if let Ok((mut guard, _)) = self.cvar.wait_timeout(pending, timeout) {
					*guard = false;
				}
			} else {
				std::thread::sleep(timeout);
			}
		}

		pub fn wait_process_exit(&self, _pid: u32) -> ProcessWaitOutcome {
			ProcessWaitOutcome::OpenFailed
		}
	}

	pub fn message_box(text: &str) {
		eprintln!("sampDE: {text}");
	}

	pub fn pick_folder(_classic: bool) -> Option<PathBuf> {
		std::env::var_os("SAMPDE_PICK_FOLDER").filter(|s| !s.is_empty()).map(PathBuf::from)
	}

	pub fn pick_open_fav() -> Option<PathBuf> {
		std::env::var_os("SAMPDE_FAV_OPEN").filter(|s| !s.is_empty()).map(PathBuf::from)
	}

	pub fn pick_save_fav() -> Option<PathBuf> {
		std::env::var_os("SAMPDE_FAV_SAVE").filter(|s| !s.is_empty()).map(PathBuf::from)
	}

	pub fn launch(exe: &Path, _args: &str, _dll: &Path) -> Result<u32, String> {
		Err(format!("cannot launch {} on non-Windows host", exe.display()))
	}

	pub fn find_game_process() -> Option<u32> {
		None
	}

	pub fn is_process_alive(_pid: u32) -> bool {
		false
	}

	pub fn has_visible_game_window(_pid: u32) -> bool {
		false
	}
}

pub use imp::{
	WakeSignal, find_game_process, has_visible_game_window, install_wine_event_loop_fix, is_process_alive, launch,
	message_box, pick_folder, pick_open_fav, pick_save_fav,
};

#[cfg(test)]
mod tests {
	use super::{RDW_INTERNALPAINT_FLAG, RDW_INVALIDATE_FLAG, RDW_VALIDATE_FLAG, translate_wine_redraw_flags};

	#[test]
	fn wine_redraw_drops_internal_paint_for_event_target() {
		assert_eq!(translate_wine_redraw_flags(RDW_INTERNALPAINT_FLAG, true), None);
	}

	#[test]
	fn wine_redraw_converts_internal_paint_to_invalidate_for_visible_window() {
		assert_eq!(translate_wine_redraw_flags(RDW_INTERNALPAINT_FLAG, false), Some(RDW_INVALIDATE_FLAG));
	}

	#[test]
	fn wine_redraw_preserves_other_flags_when_replacing_internal_paint() {
		const RDW_UPDATENOW: u32 = 0x0100;
		assert_eq!(
			translate_wine_redraw_flags(RDW_INTERNALPAINT_FLAG | RDW_UPDATENOW, false),
			Some(RDW_INVALIDATE_FLAG | RDW_UPDATENOW),
		);
		assert_eq!(
			translate_wine_redraw_flags(RDW_INTERNALPAINT_FLAG | RDW_UPDATENOW, true),
			Some(RDW_INVALIDATE_FLAG | RDW_UPDATENOW),
		);
	}

	#[test]
	fn wine_redraw_does_not_invalidate_when_validate_is_set() {
		assert_eq!(
			translate_wine_redraw_flags(RDW_INTERNALPAINT_FLAG | RDW_VALIDATE_FLAG, false),
			Some(RDW_VALIDATE_FLAG),
		);
	}

	#[test]
	fn wine_redraw_leaves_non_internal_paint_flags_unchanged() {
		const RDW_ERASE: u32 = 0x0004;
		let flags = RDW_INVALIDATE_FLAG | RDW_ERASE;
		assert_eq!(translate_wine_redraw_flags(flags, false), Some(flags));
		assert_eq!(translate_wine_redraw_flags(flags, true), Some(flags));
	}

	#[test]
	fn utf16_ascii_comparisons_match_without_allocations() {
		let to_u16 = |s: &str| s.encode_utf16().collect::<Vec<u16>>();
		assert!(super::eq_ignore_ascii_case_u16(&to_u16("sanandreas.exe"), "SanAndreas.exe"));
		assert!(!super::eq_ignore_ascii_case_u16(&to_u16("SanAndreas.ex"), "SanAndreas.exe"));
		assert!(!super::eq_ignore_ascii_case_u16(&[0x0141], "L"));
		assert!(super::eq_exact_ascii_u16(&to_u16("Winit Thread Event Target"), "Winit Thread Event Target"));
		assert!(!super::eq_exact_ascii_u16(&to_u16("winit thread event target"), "Winit Thread Event Target"));
	}
}
