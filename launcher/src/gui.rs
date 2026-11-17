use std::path::PathBuf;

slint::slint! {
	#[edition = "1.19"]
	import { Button, LineEdit, GridBox, VerticalBox } from "std-widgets.slint";

	export component Launcher inherits Window {
		title: "sampDE";
		preferred-width: 440px;
		in-out property <string> nick;
		in-out property <string> address;
		in-out property <string> password;
		in-out property <string> game;
		in property <string> status;
		callback connect();

		VerticalBox {
			GridBox {
				vertical-stretch: 0;
				Row {
					Text { text: "Nickname"; vertical-alignment: center; }
					LineEdit { text <=> root.nick; accepted => { root.connect(); } }
				}
				Row {
					Text { text: "Address"; vertical-alignment: center; }
					LineEdit { text <=> root.address; placeholder-text: "host:port"; accepted => { root.connect(); } }
				}
				Row {
					Text { text: "Password"; vertical-alignment: center; }
					LineEdit { text <=> root.password; input-type: InputType.password; placeholder-text: "optional"; accepted => { root.connect(); } }
				}
				Row {
					Text { text: "Game folder"; vertical-alignment: center; }
					LineEdit { text <=> root.game; }
				}
			}
			Button { text: "Connect"; primary: true; clicked => { root.connect(); } }
			Text { text: root.status; wrap: word-wrap; }
			Rectangle { vertical-stretch: 1; }
		}
	}
}

/// `sampde.cfg` next to the executable: one `key=value` per line.
fn config_path() -> Option<PathBuf> {
	Some(std::env::current_exe().ok()?.with_file_name("sampde.cfg"))
}

fn load() -> Vec<(String, String)> {
	let text = config_path().and_then(|p| std::fs::read_to_string(p).ok()).unwrap_or_default();
	text.lines().filter_map(|l| l.split_once('=')).map(|(k, v)| (k.to_owned(), v.to_owned())).collect()
}

fn save(ui: &Launcher) {
	let text = format!("nick={}\naddress={}\ngame={}\n", ui.get_nick(), ui.get_address(), ui.get_game());
	if let Some(path) = config_path() {
		let _ = std::fs::write(path, text);
	}
}

pub fn run() -> Result<(), String> {
	let ui = Launcher::new().map_err(|e| e.to_string())?;
	for (key, value) in load() {
		match key.as_str() {
			"nick" => ui.set_nick(value.into()),
			"address" => ui.set_address(value.into()),
			"game" => ui.set_game(value.into()),
			_ => {}
		}
	}
	if ui.get_game().is_empty() {
		if let Some(dir) = std::env::var_os("SAMPDE_GAME_DIR") {
			ui.set_game(dir.to_string_lossy().as_ref().into());
		}
	}
	let weak = ui.as_weak();
	ui.on_connect(move || {
		let ui = weak.unwrap();
		save(&ui);
		let address = ui.get_address();
		let (host, port) = match address.rsplit_once(':') {
			Some((host, port)) => (host, port.parse().ok()),
			None => (address.as_str(), Some(7777)),
		};
		let password = ui.get_password();
		let result = match port {
			Some(port) if !host.is_empty() && !ui.get_nick().is_empty() => crate::start(&crate::Args {
				nick: ui.get_nick().into(),
				host: host.into(),
				port,
				password: (!password.is_empty()).then(|| password.into()),
				game: PathBuf::from(ui.get_game().as_str()),
				game_args: Vec::new(),
			}),
			_ => Err("Enter a nickname and a host[:port] address.".into()),
		};
		ui.set_status(match result {
			Ok(()) => "Game started.".into(),
			Err(e) => e.into(),
		});
	});
	ui.run().map_err(|e| e.to_string())
}
