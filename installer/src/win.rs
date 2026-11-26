use std::path::Path;

#[cfg_attr(not(windows), allow(dead_code))]
pub struct UninstallRegInfo<'a> {
	pub version: &'a str,
	pub install_dir: &'a Path,
	pub game_dir: &'a Path,
	pub estimated_kb: u32,
}

#[cfg(windows)]
mod imp {
	use std::ffi::{OsStr, OsString, c_void};
	use std::os::windows::ffi::{OsStrExt, OsStringExt};
	use std::path::{Path, PathBuf};
	use std::ptr::{null, null_mut};

	use windows_sys::Win32::Foundation::{CloseHandle, INVALID_HANDLE_VALUE, MAX_PATH};
	use windows_sys::Win32::System::Com::{
		CLSCTX_INPROC_SERVER, COINIT_APARTMENTTHREADED, CoCreateInstance, CoInitializeEx, CoTaskMemFree, CoUninitialize,
	};
	use windows_sys::Win32::System::Diagnostics::ToolHelp::{
		CreateToolhelp32Snapshot, PROCESSENTRY32W, Process32FirstW, Process32NextW, TH32CS_SNAPPROCESS,
	};
	use windows_sys::Win32::System::Registry::{
		HKEY, HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE, KEY_READ, KEY_WOW64_32KEY, KEY_WRITE, REG_DWORD, REG_SZ, RegCloseKey,
		RegCreateKeyExW, RegDeleteTreeW, RegOpenKeyExW, RegQueryValueExW, RegSetValueExW,
	};
	use windows_sys::Win32::System::Threading::{
		CREATE_NO_WINDOW, CreateProcessW, PROCESS_INFORMATION, STARTUPINFOW,
	};
	use windows_sys::Win32::UI::Shell::{
		BIF_NEWDIALOGSTYLE, BIF_RETURNONLYFSDIRS, BROWSEINFOW, FOLDERID_Desktop, FOLDERID_LocalAppData, FOLDERID_ProgramData,
		FOLDERID_Programs, SHBrowseForFolderW, SHGetKnownFolderPath, SHGetPathFromIDListW,
	};
	use windows_sys::Win32::UI::WindowsAndMessaging::{MB_ICONERROR, MessageBoxW};
	use windows_sys::core::{GUID, HRESULT};

	use super::UninstallRegInfo;

	const UNINSTALL_KEY: &str = r"Software\Microsoft\Windows\CurrentVersion\Uninstall\sampDE";
	const SAMP_CLASS_KEY: &str = r"Software\Classes\samp";

	const CLSID_SHELL_LINK: GUID = GUID::from_u128(0x00021401_0000_0000_C000_000000000046);
	const IID_ISHELL_LINK_W: GUID = GUID::from_u128(0x000214F9_0000_0000_C000_000000000046);
	const IID_IPERSIST_FILE: GUID = GUID::from_u128(0x0000010B_0000_0000_C000_000000000046);

	#[repr(C)]
	struct IShellLinkWVtbl {
		query_interface: unsafe extern "system" fn(*mut IShellLinkW, *const GUID, *mut *mut c_void) -> HRESULT,
		add_ref: unsafe extern "system" fn(*mut IShellLinkW) -> u32,
		release: unsafe extern "system" fn(*mut IShellLinkW) -> u32,
		_get_path: *const c_void,
		_get_id_list: *const c_void,
		_set_id_list: *const c_void,
		_get_description: *const c_void,
		set_description: unsafe extern "system" fn(*mut IShellLinkW, *const u16) -> HRESULT,
		_get_working_directory: *const c_void,
		set_working_directory: unsafe extern "system" fn(*mut IShellLinkW, *const u16) -> HRESULT,
		_get_arguments: *const c_void,
		_set_arguments: *const c_void,
		_get_hotkey: *const c_void,
		_set_hotkey: *const c_void,
		_get_show_cmd: *const c_void,
		_set_show_cmd: *const c_void,
		_get_icon_location: *const c_void,
		set_icon_location: unsafe extern "system" fn(*mut IShellLinkW, *const u16, i32) -> HRESULT,
		_set_relative_path: *const c_void,
		_resolve: *const c_void,
		set_path: unsafe extern "system" fn(*mut IShellLinkW, *const u16) -> HRESULT,
	}

	#[repr(C)]
	struct IShellLinkW {
		vtbl: *const IShellLinkWVtbl,
	}

	#[repr(C)]
	struct IPersistFileVtbl {
		_query_interface: *const c_void,
		_add_ref: *const c_void,
		release: unsafe extern "system" fn(*mut IPersistFile) -> u32,
		_get_class_id: *const c_void,
		_is_dirty: *const c_void,
		_load: *const c_void,
		save: unsafe extern "system" fn(*mut IPersistFile, *const u16, i32) -> HRESULT,
	}

	#[repr(C)]
	struct IPersistFile {
		vtbl: *const IPersistFileVtbl,
	}

	fn wide(s: &OsStr) -> Vec<u16> {
		s.encode_wide().chain(Some(0)).collect()
	}

	fn wide_str(s: &str) -> Vec<u16> {
		wide(OsStr::new(s))
	}

	fn known_folder(id: &GUID) -> Option<PathBuf> {
		unsafe {
			let mut raw: *mut u16 = null_mut();
			if SHGetKnownFolderPath(id, 0, null_mut(), &mut raw) != 0 || raw.is_null() {
				return None;
			}
			let mut len = 0usize;
			while *raw.add(len) != 0 {
				len += 1;
			}
			let slice = std::slice::from_raw_parts(raw, len);
			let path = PathBuf::from(OsString::from_wide(slice));
			CoTaskMemFree(raw.cast());
			Some(path)
		}
	}

	pub fn default_install_dir() -> PathBuf {
		if let Some(local) = known_folder(&FOLDERID_LocalAppData)
			.or_else(|| std::env::var_os("LOCALAPPDATA").map(PathBuf::from))
		{
			return local.join("Programs").join("sampDE");
		}
		PathBuf::from(r"C:\Users\Public\sampDE")
	}

	pub fn start_menu_shortcut_path() -> Option<PathBuf> {
		known_folder(&FOLDERID_Programs).map(|p| p.join("sampDE.lnk"))
	}

	pub fn desktop_shortcut_path() -> Option<PathBuf> {
		known_folder(&FOLDERID_Desktop).map(|p| p.join("sampDE.lnk"))
	}

	pub fn epic_manifests_dir() -> Option<PathBuf> {
		known_folder(&FOLDERID_ProgramData)
			.or_else(|| std::env::var_os("ProgramData").map(PathBuf::from))
			.map(|p| p.join("Epic").join("EpicGamesLauncher").join("Data").join("Manifests"))
	}

	pub fn read_reg_sz(hklm: bool, wow64_32: bool, subkey: &str, value: &str) -> Option<String> {
		let root = if hklm { HKEY_LOCAL_MACHINE } else { HKEY_CURRENT_USER };
		let subkey_w = wide_str(subkey);
		let value_w = wide_str(value);
		let access = KEY_READ | if wow64_32 { KEY_WOW64_32KEY } else { 0 };
		unsafe {
			let mut hkey: HKEY = null_mut();
			if RegOpenKeyExW(root, subkey_w.as_ptr(), 0, access, &mut hkey) != 0 {
				return None;
			}
			let mut typ = 0u32;
			let mut byte_len = 0u32;
			let q1 = RegQueryValueExW(hkey, value_w.as_ptr(), null_mut(), &mut typ, null_mut(), &mut byte_len);
			if q1 != 0 || byte_len < 2 || (typ != REG_SZ && typ != 2) {
				RegCloseKey(hkey);
				return None;
			}
			let mut buf = vec![0u16; (byte_len as usize).div_ceil(2)];
			let q2 = RegQueryValueExW(
				hkey,
				value_w.as_ptr(),
				null_mut(),
				&mut typ,
				buf.as_mut_ptr().cast(),
				&mut byte_len,
			);
			RegCloseKey(hkey);
			if q2 != 0 {
				return None;
			}
			let len = buf.iter().position(|&c| c == 0).unwrap_or(buf.len());
			Some(OsString::from_wide(&buf[..len]).to_string_lossy().into_owned())
		}
	}

	fn set_reg_sz(hkey: HKEY, name: Option<&str>, value: &str) -> Result<(), String> {
		let name_w = name.map(wide_str);
		let val_w = wide_str(value);
		let bytes = (val_w.len() * 2) as u32;
		let rc = unsafe {
			RegSetValueExW(
				hkey,
				name_w.as_ref().map_or(null(), |n| n.as_ptr()),
				0,
				REG_SZ,
				val_w.as_ptr().cast(),
				bytes,
			)
		};
		if rc == 0 {
			Ok(())
		} else {
			Err(format!("Failed writing registry value (error {rc})"))
		}
	}

	fn set_reg_dword(hkey: HKEY, name: &str, value: u32) -> Result<(), String> {
		let name_w = wide_str(name);
		let bytes = value.to_le_bytes();
		let rc = unsafe { RegSetValueExW(hkey, name_w.as_ptr(), 0, REG_DWORD, bytes.as_ptr(), 4) };
		if rc == 0 {
			Ok(())
		} else {
			Err(format!("Failed writing registry DWORD {name} (error {rc})"))
		}
	}

	fn create_hkcu_key(subkey: &str) -> Result<HKEY, String> {
		let subkey_w = wide_str(subkey);
		let mut hkey: HKEY = null_mut();
		let rc = unsafe {
			RegCreateKeyExW(
				HKEY_CURRENT_USER,
				subkey_w.as_ptr(),
				0,
				null(),
				0,
				KEY_WRITE,
				null(),
				&mut hkey,
				null_mut(),
			)
		};
		if rc == 0 {
			Ok(hkey)
		} else {
			Err(format!("Cannot create HKCU\\{subkey} (error {rc})"))
		}
	}

	pub fn write_uninstall_entry(info: &UninstallRegInfo<'_>) -> Result<(), String> {
		let hkey = create_hkcu_key(UNINSTALL_KEY)?;
		let install_str = info.install_dir.to_string_lossy();
		let game_str = info.game_dir.to_string_lossy();
		let exe_str = info.install_dir.join("sampde.exe").to_string_lossy().into_owned();
		let uninstall_exe = info.install_dir.join("uninstall.exe").to_string_lossy().into_owned();
		let res = (|| -> Result<(), String> {
			set_reg_sz(hkey, Some("DisplayName"), "sampDE")?;
			set_reg_sz(hkey, Some("DisplayIcon"), &format!("{exe_str},0"))?;
			set_reg_sz(hkey, Some("DisplayVersion"), info.version)?;
			set_reg_sz(hkey, Some("Publisher"), "sampDE")?;
			set_reg_sz(hkey, Some("InstallLocation"), &install_str)?;
			set_reg_sz(hkey, Some("UninstallString"), &format!("\"{uninstall_exe}\" --uninstall"))?;
			set_reg_sz(hkey, Some("GameLocation"), &game_str)?;
			set_reg_dword(hkey, "EstimatedSize", info.estimated_kb)?;
			set_reg_dword(hkey, "NoModify", 1)?;
			set_reg_dword(hkey, "NoRepair", 1)?;
			Ok(())
		})();
		unsafe { RegCloseKey(hkey) };
		res
	}

	pub fn read_installed_locations() -> (Option<PathBuf>, Option<PathBuf>) {
		let install = read_reg_sz(false, false, UNINSTALL_KEY, "InstallLocation")
			.filter(|s| !s.is_empty())
			.map(PathBuf::from);
		let game = read_reg_sz(false, false, UNINSTALL_KEY, "GameLocation")
			.filter(|s| !s.is_empty())
			.map(PathBuf::from);
		(install, game)
	}

	pub fn delete_uninstall_entry() -> Result<(), String> {
		let key_w = wide_str(UNINSTALL_KEY);
		let rc = unsafe { RegDeleteTreeW(HKEY_CURRENT_USER, key_w.as_ptr()) };
		if rc == 0 || rc == 2 {
			Ok(())
		} else {
			Err(format!("Failed removing uninstall registry key (error {rc})"))
		}
	}

	pub fn register_samp_protocol(exe: &Path) -> Result<(), String> {
		let exe_str = exe.to_string_lossy();
		let root = create_hkcu_key(SAMP_CLASS_KEY)?;
		let r1 = (|| -> Result<(), String> {
			set_reg_sz(root, None, "URL:sampDE Protocol")?;
			set_reg_sz(root, Some("URL Protocol"), "")?;
			Ok(())
		})();
		unsafe { RegCloseKey(root) };
		r1?;

		let icon = create_hkcu_key(r"Software\Classes\samp\DefaultIcon")?;
		let r2 = set_reg_sz(icon, None, &format!("{exe_str},0"));
		unsafe { RegCloseKey(icon) };
		r2?;

		let cmd = create_hkcu_key(r"Software\Classes\samp\shell\open\command")?;
		let r3 = set_reg_sz(cmd, None, &format!("\"{exe_str}\" \"%1\""));
		unsafe { RegCloseKey(cmd) };
		r3
	}

	pub fn unregister_samp_protocol() -> Result<(), String> {
		let cmd = read_reg_sz(false, false, r"Software\Classes\samp\shell\open\command", "");
		let belongs_to_us = cmd
			.as_deref()
			.is_some_and(|c| c.to_ascii_lowercase().contains("sampde.exe"));
		if !belongs_to_us {
			return Ok(());
		}
		let key_w = wide_str(SAMP_CLASS_KEY);
		let rc = unsafe { RegDeleteTreeW(HKEY_CURRENT_USER, key_w.as_ptr()) };
		if rc == 0 || rc == 2 {
			Ok(())
		} else {
			Err(format!("Failed removing samp:// handler (error {rc})"))
		}
	}

	pub fn create_shortcut(
		lnk_path: &Path,
		target: &Path,
		working_dir: &Path,
		icon: &Path,
		description: &str,
	) -> Result<(), String> {
		if let Some(parent) = lnk_path.parent() {
			std::fs::create_dir_all(parent)
				.map_err(|e| format!("Cannot create shortcut folder {}: {e}", parent.display()))?;
		}
		unsafe {
			let hr_init = CoInitializeEx(null(), COINIT_APARTMENTTHREADED as u32);
			let result = (|| -> Result<(), String> {
				let mut link: *mut IShellLinkW = null_mut();
				let hr = CoCreateInstance(
					&CLSID_SHELL_LINK,
					null_mut(),
					CLSCTX_INPROC_SERVER,
					&IID_ISHELL_LINK_W,
					(&mut link as *mut *mut IShellLinkW).cast(),
				);
				if hr < 0 || link.is_null() {
					return Err(format!("CoCreateInstance(IShellLinkW) failed (0x{:08x})", hr as u32));
				}

				let res = (|| -> Result<(), String> {
					let vtbl = &*(*link).vtbl;
					let target_w = wide(target.as_os_str());
					let work_w = wide(working_dir.as_os_str());
					let icon_w = wide(icon.as_os_str());
					let desc_w = wide_str(description);
					if (vtbl.set_path)(link, target_w.as_ptr()) < 0 {
						return Err("IShellLinkW::SetPath failed".into());
					}
					if (vtbl.set_working_directory)(link, work_w.as_ptr()) < 0 {
						return Err("IShellLinkW::SetWorkingDirectory failed".into());
					}
					if (vtbl.set_icon_location)(link, icon_w.as_ptr(), 0) < 0 {
						return Err("IShellLinkW::SetIconLocation failed".into());
					}
					if (vtbl.set_description)(link, desc_w.as_ptr()) < 0 {
						return Err("IShellLinkW::SetDescription failed".into());
					}

					let mut persist: *mut IPersistFile = null_mut();
					let hr_qi = (vtbl.query_interface)(
						link,
						&IID_IPERSIST_FILE,
						(&mut persist as *mut *mut IPersistFile).cast(),
					);
					if hr_qi < 0 || persist.is_null() {
						return Err(format!("QueryInterface(IPersistFile) failed (0x{:08x})", hr_qi as u32));
					}
					let lnk_w = wide(lnk_path.as_os_str());
					let hr_save = ((*(*persist).vtbl).save)(persist, lnk_w.as_ptr(), 1);
					((*(*persist).vtbl).release)(persist);
					if hr_save < 0 {
						return Err(format!("IPersistFile::Save failed (0x{:08x})", hr_save as u32));
					}
					Ok(())
				})();

				((*(*link).vtbl).release)(link);
				res
			})();

			if hr_init >= 0 {
				CoUninitialize();
			}
			result
		}
	}

	pub fn running_blocking_processes() -> Vec<String> {
		let mut found = Vec::new();
		unsafe {
			let snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
			if snap == INVALID_HANDLE_VALUE || snap.is_null() {
				return found;
			}
			let mut entry: PROCESSENTRY32W = std::mem::zeroed();
			entry.dwSize = size_of::<PROCESSENTRY32W>() as u32;
			if Process32FirstW(snap, &mut entry) != 0 {
				loop {
					let len = entry.szExeFile.iter().position(|&c| c == 0).unwrap_or(entry.szExeFile.len());
					let name = OsString::from_wide(&entry.szExeFile[..len]).to_string_lossy().into_owned();
					if name.eq_ignore_ascii_case("sampde.exe") && !found.iter().any(|s: &String| s == "sampDE") {
						found.push("sampDE".into());
					} else if name.eq_ignore_ascii_case("SanAndreas.exe")
						&& !found.iter().any(|s: &String| s == "GTA: San Andreas")
					{
						found.push("GTA: San Andreas".into());
					}
					if Process32NextW(snap, &mut entry) == 0 {
						break;
					}
				}
			}
			CloseHandle(snap);
		}
		found
	}

	pub fn pick_folder(prompt: &str, env_override: &str) -> Option<PathBuf> {
		if let Some(p) = std::env::var_os(env_override).filter(|s| !s.is_empty()) {
			return Some(PathBuf::from(p));
		}
		let title = wide_str(prompt);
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

	pub fn launch_exe(exe: &Path) -> Result<(), String> {
		let app = wide(exe.as_os_str());
		let mut cmd = wide_str(&format!("\"{}\"", exe.display()));
		let dir = exe.parent().map(|d| wide(d.as_os_str()));
		unsafe {
			let si = STARTUPINFOW { cb: size_of::<STARTUPINFOW>() as u32, ..std::mem::zeroed() };
			let mut pi: PROCESS_INFORMATION = std::mem::zeroed();
			let ok = CreateProcessW(
				app.as_ptr(),
				cmd.as_mut_ptr(),
				null(),
				null(),
				0,
				0,
				null(),
				dir.as_ref().map_or(null(), |d| d.as_ptr()),
				&si,
				&mut pi,
			);
			if ok == 0 {
				return Err(format!("Cannot launch {}: {}", exe.display(), std::io::Error::last_os_error()));
			}
			CloseHandle(pi.hThread);
			CloseHandle(pi.hProcess);
			Ok(())
		}
	}

	pub fn schedule_self_delete(exe_path: &Path, install_dir: &Path) {
		let exe_s = exe_path.to_string_lossy().replace('"', "");
		let dir_s = install_dir.to_string_lossy().replace('"', "");
		let cmdline = format!("cmd.exe /C ping 127.0.0.1 -n 3 >nul & del /f /q \"{exe_s}\" & rmdir \"{dir_s}\"");
		let mut cmd_w = wide_str(&cmdline);
		unsafe {
			let si = STARTUPINFOW { cb: size_of::<STARTUPINFOW>() as u32, ..std::mem::zeroed() };
			let mut pi: PROCESS_INFORMATION = std::mem::zeroed();
			if CreateProcessW(
				null(),
				cmd_w.as_mut_ptr(),
				null(),
				null(),
				0,
				CREATE_NO_WINDOW,
				null(),
				null(),
				&si,
				&mut pi,
			) != 0
			{
				CloseHandle(pi.hThread);
				CloseHandle(pi.hProcess);
			}
		}
	}

	pub fn message_box(text: &str) {
		let text_w = wide_str(text);
		let title_w = wide_str("sampDE Setup");
		unsafe { MessageBoxW(null_mut(), text_w.as_ptr(), title_w.as_ptr(), MB_ICONERROR) };
	}
}

#[cfg(not(windows))]
mod imp {
	use std::path::{Path, PathBuf};

	use super::UninstallRegInfo;

	pub fn default_install_dir() -> PathBuf {
		std::env::var_os("HOME")
			.map(PathBuf::from)
			.unwrap_or_else(|| PathBuf::from("/tmp"))
			.join(".local/share/sampDE")
	}

	pub fn start_menu_shortcut_path() -> Option<PathBuf> {
		None
	}

	pub fn desktop_shortcut_path() -> Option<PathBuf> {
		None
	}

	pub fn epic_manifests_dir() -> Option<PathBuf> {
		None
	}

	pub fn read_reg_sz(_hklm: bool, _wow64_32: bool, _subkey: &str, _value: &str) -> Option<String> {
		None
	}

	pub fn write_uninstall_entry(_info: &UninstallRegInfo<'_>) -> Result<(), String> {
		Ok(())
	}

	pub fn read_installed_locations() -> (Option<PathBuf>, Option<PathBuf>) {
		(None, None)
	}

	pub fn delete_uninstall_entry() -> Result<(), String> {
		Ok(())
	}

	pub fn register_samp_protocol(_exe: &Path) -> Result<(), String> {
		Ok(())
	}

	pub fn unregister_samp_protocol() -> Result<(), String> {
		Ok(())
	}

	pub fn create_shortcut(
		_lnk_path: &Path,
		_target: &Path,
		_working_dir: &Path,
		_icon: &Path,
		_description: &str,
	) -> Result<(), String> {
		Ok(())
	}

	pub fn running_blocking_processes() -> Vec<String> {
		Vec::new()
	}

	pub fn pick_folder(_prompt: &str, env_override: &str) -> Option<PathBuf> {
		std::env::var_os(env_override).filter(|s| !s.is_empty()).map(PathBuf::from)
	}

	pub fn launch_exe(_exe: &Path) -> Result<(), String> {
		Ok(())
	}

	pub fn schedule_self_delete(_exe_path: &Path, _install_dir: &Path) {}

	pub fn message_box(text: &str) {
		eprintln!("sampDE Setup: {text}");
	}
}

pub use imp::*;
