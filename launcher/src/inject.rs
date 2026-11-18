#[cfg(windows)]
mod imp {
	use std::ffi::OsStr;
	use std::os::windows::ffi::OsStrExt;
	use std::path::Path;
	use std::ptr::null;

	use windows_sys::Win32::Foundation::{CloseHandle, HANDLE, WAIT_OBJECT_0};
	use windows_sys::Win32::System::Diagnostics::Debug::WriteProcessMemory;
	use windows_sys::Win32::System::LibraryLoader::{GetModuleHandleW, GetProcAddress};
	use windows_sys::Win32::System::Memory::{MEM_COMMIT, MEM_RELEASE, MEM_RESERVE, PAGE_READWRITE, VirtualAllocEx, VirtualFreeEx};
	use windows_sys::Win32::System::Threading::{
		CREATE_SUSPENDED, CreateProcessW, CreateRemoteThread, GetExitCodeThread, PROCESS_INFORMATION, ResumeThread, STARTUPINFOW,
		TerminateProcess, WaitForSingleObject,
	};
	use windows_sys::Win32::UI::WindowsAndMessaging::{MB_ICONERROR, MessageBoxW};

	pub fn message_box(text: &str) {
		let text = wide(OsStr::new(text));
		let title = wide(OsStr::new("sampDE"));
		unsafe { MessageBoxW(std::ptr::null_mut(), text.as_ptr(), title.as_ptr(), MB_ICONERROR) };
	}

	pub(super) fn wide(s: &OsStr) -> Vec<u16> {
		s.encode_wide().chain(Some(0)).collect()
	}

	/// Starts `exe` suspended, loads `dll` into it, then lets it run (same flow as the original SA-MP launcher).
	pub fn launch(exe: &Path, args: &str, dll: &Path) -> Result<(), String> {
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

			let result = load_library(pi.hProcess, &dll);
			if result.is_ok() {
				ResumeThread(pi.hThread);
			} else {
				TerminateProcess(pi.hProcess, 1);
			}
			CloseHandle(pi.hThread);
			CloseHandle(pi.hProcess);
			result
		}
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
	use std::path::Path;

	pub fn message_box(text: &str) {
		eprintln!("sampDE: {text}");
	}

	pub fn launch(exe: &Path, _args: &str, _dll: &Path) -> Result<(), String> {
		Err(format!("cannot launch {} on non-Windows host", exe.display()))
	}
}

pub use imp::{launch, message_box};
