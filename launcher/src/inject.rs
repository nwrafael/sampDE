#[cfg(windows)]
mod imp {
	use std::ffi::{OsStr, OsString};
	use std::os::windows::ffi::{OsStrExt, OsStringExt};
	use std::path::{Path, PathBuf};
	use std::ptr::{null, null_mut};

	use windows_sys::Win32::Foundation::{CloseHandle, HANDLE, HWND, INVALID_HANDLE_VALUE, LPARAM, MAX_PATH, RECT, WAIT_OBJECT_0, WAIT_TIMEOUT};
	use windows_sys::Win32::System::Com::{COINIT_APARTMENTTHREADED, CoInitializeEx, CoTaskMemFree, CoUninitialize};
	use windows_sys::Win32::System::Diagnostics::Debug::WriteProcessMemory;
	use windows_sys::Win32::System::Diagnostics::ToolHelp::{
		CreateToolhelp32Snapshot, PROCESSENTRY32W, Process32FirstW, Process32NextW, TH32CS_SNAPPROCESS,
	};
	use windows_sys::Win32::System::LibraryLoader::{GetModuleHandleW, GetProcAddress};
	use windows_sys::Win32::System::Memory::{MEM_COMMIT, MEM_RELEASE, MEM_RESERVE, PAGE_READWRITE, VirtualAllocEx, VirtualFreeEx};
	use windows_sys::Win32::System::Threading::{
		CREATE_SUSPENDED, CreateProcessW, CreateRemoteThread, GetExitCodeThread, OpenProcess, PROCESS_INFORMATION,
		PROCESS_QUERY_LIMITED_INFORMATION, PROCESS_SYNCHRONIZE, ResumeThread, STARTUPINFOW, TerminateProcess, WaitForSingleObject,
	};
	use windows_sys::Win32::UI::Controls::Dialogs::{
		GetOpenFileNameW, GetSaveFileNameW, OFN_FILEMUSTEXIST, OFN_HIDEREADONLY, OFN_NOCHANGEDIR, OFN_PATHMUSTEXIST, OPENFILENAMEW,
	};
	use windows_sys::Win32::UI::Shell::{BIF_NEWDIALOGSTYLE, BIF_RETURNONLYFSDIRS, BROWSEINFOW, SHBrowseForFolderW, SHGetPathFromIDListW};
	use windows_sys::Win32::UI::WindowsAndMessaging::{
		EnumWindows, GetClassNameW, GetClientRect, GetWindowRect, GetWindowThreadProcessId, IsWindowVisible, MB_ICONERROR, MessageBoxW,
	};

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
		let dll = wide(dll.as_os_str());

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
			let result = load_library(pi.hProcess, &dll);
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
					let name = String::from_utf16_lossy(&entry.szExeFile[..len]);
					if name.eq_ignore_ascii_case("SanAndreas.exe") {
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
				let cls = String::from_utf16_lossy(&cls_buf[..cls_len as usize]);
				if cls.eq_ignore_ascii_case("sampde_loading") {
					ctx.found = true;
					return 0;
				}
				if cls.eq_ignore_ascii_case("UnrealWindow") && w >= 200 && h >= 150 {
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

	unsafe fn load_library(process: HANDLE, dll: &[u16]) -> Result<(), String> {
		unsafe {
			let size = dll.len() * 2;
			let remote = VirtualAllocEx(process, null(), size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
			if remote.is_null() {
				return Err(format!("VirtualAllocEx: {}", std::io::Error::last_os_error()));
			}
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
				let mut module = 0u32;
				GetExitCodeThread(thread, &mut module);
				CloseHandle(thread);
				match (waited, module) {
					(WAIT_OBJECT_0, 0) => Err("LoadLibraryW failed in the game process".into()),
					(WAIT_OBJECT_0, _) => Ok(()),
					_ => Err("timed out loading sampde.dll".into()),
				}
			})();
			VirtualFreeEx(process, remote, 0, MEM_RELEASE);
			result
		}
	}
}

#[cfg(not(windows))]
mod imp {
	use std::path::{Path, PathBuf};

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
	find_game_process, has_visible_game_window, is_process_alive, launch, message_box, pick_folder, pick_open_fav, pick_save_fav,
};
