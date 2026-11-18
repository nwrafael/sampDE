slint::slint! {
	#[edition = "1.19"]

	export struct ServerRow {
		id: int,
		hostname: string,
		address: string,
		players-text: string,
		ping-text: string,
		ping-tier: int,
		gamemode: string,
		language: string,
		passworded: bool,
		has-saved-password: bool,
		online: bool,
		querying: bool,
	}

	export struct PlayerRow {
		name: string,
		score: string,
	}

	export struct RuleRow {
		name: string,
		value: string,
	}

	component VectorIcon inherits Rectangle {
		in property <string> kind;
		in property <color> tint: #eceef2;
		width: 16px;
		height: 16px;
		background: transparent;

		if root.kind == "play" : Path {
			width: 16px;
			height: 16px;
			viewbox-width: 16;
			viewbox-height: 16;
			fill: root.tint;
			commands: "M 4 2.5 L 13.5 8 L 4 13.5 Z";
		}

		if root.kind == "plus" : Path {
			width: 16px;
			height: 16px;
			viewbox-width: 16;
			viewbox-height: 16;
			stroke: root.tint;
			stroke-width: 1.6px;
			commands: "M 8 2.5 L 8 13.5 M 2.5 8 L 13.5 8";
		}

		if root.kind == "edit" : Path {
			width: 16px;
			height: 16px;
			viewbox-width: 16;
			viewbox-height: 16;
			stroke: root.tint;
			stroke-width: 1.4px;
			fill: transparent;
			commands: "M 11.2 2.4 L 13.6 4.8 L 5.8 12.6 L 2.8 13.2 L 3.4 10.2 Z";
		}

		if root.kind == "trash" : Path {
			width: 16px;
			height: 16px;
			viewbox-width: 16;
			viewbox-height: 16;
			stroke: root.tint;
			stroke-width: 1.4px;
			fill: transparent;
			commands: "M 2.8 4.5 L 13.2 4.5 M 6 4.5 L 6 2.8 L 10 2.8 L 10 4.5 M 4.4 4.5 L 5.1 13.4 L 10.9 13.4 L 11.6 4.5";
		}

		if root.kind == "close" : Path {
			width: 16px;
			height: 16px;
			viewbox-width: 16;
			viewbox-height: 16;
			stroke: root.tint;
			stroke-width: 1.6px;
			commands: "M 3.8 3.8 L 12.2 12.2 M 12.2 3.8 L 3.8 12.2";
		}

		if root.kind == "refresh" : Path {
			width: 16px;
			height: 16px;
			viewbox-width: 16;
			viewbox-height: 16;
			stroke: root.tint;
			stroke-width: 1.5px;
			fill: transparent;
			commands: "M 12.8 8 A 4.8 4.8 0 1 1 11.4 4.6 M 13 2.4 L 13 5.6 L 9.8 5.6";
		}

		if root.kind == "settings" : Path {
			width: 16px;
			height: 16px;
			viewbox-width: 16;
			viewbox-height: 16;
			stroke: root.tint;
			stroke-width: 1.4px;
			fill: transparent;
			commands: "M 2.5 4.2 L 6.2 4.2 M 9.2 4.2 L 13.5 4.2 M 7.7 2.7 A 1.5 1.5 0 1 0 7.7 5.7 A 1.5 1.5 0 1 0 7.7 2.7 M 2.5 8 L 9.2 8 M 12.2 8 L 13.5 8 M 10.7 6.5 A 1.5 1.5 0 1 0 10.7 9.5 A 1.5 1.5 0 1 0 10.7 6.5 M 2.5 11.8 L 4.8 11.8 M 7.8 11.8 L 13.5 11.8 M 6.3 10.3 A 1.5 1.5 0 1 0 6.3 13.3 A 1.5 1.5 0 1 0 6.3 10.3";
		}

		if root.kind == "lock" : Path {
			width: 16px;
			height: 16px;
			viewbox-width: 16;
			viewbox-height: 16;
			stroke: root.tint;
			stroke-width: 1.4px;
			fill: transparent;
			commands: "M 5.2 7.2 L 5.2 5.2 A 2.8 2.8 0 0 1 10.8 5.2 L 10.8 7.2 M 3.8 7.2 L 12.2 7.2 L 12.2 13.4 L 3.8 13.4 Z";
		}

		if root.kind == "unlock" : Path {
			width: 16px;
			height: 16px;
			viewbox-width: 16;
			viewbox-height: 16;
			stroke: root.tint;
			stroke-width: 1.4px;
			fill: transparent;
			commands: "M 5.2 7.2 L 5.2 5.0 A 2.8 2.8 0 0 1 10.4 3.8 M 3.8 7.2 L 12.2 7.2 L 12.2 13.4 L 3.8 13.4 Z";
		}

		if root.kind == "search" : Path {
			width: 16px;
			height: 16px;
			viewbox-width: 16;
			viewbox-height: 16;
			stroke: root.tint;
			stroke-width: 1.5px;
			fill: transparent;
			commands: "M 7 3 A 4 4 0 1 0 7 11 A 4 4 0 1 0 7 3 M 10 10 L 13.2 13.2";
		}

		if root.kind == "folder" : Path {
			width: 16px;
			height: 16px;
			viewbox-width: 16;
			viewbox-height: 16;
			stroke: root.tint;
			stroke-width: 1.4px;
			fill: transparent;
			commands: "M 2.2 4 L 6.2 4 L 7.6 5.6 L 13.8 5.6 L 13.8 12.6 L 2.2 12.6 Z";
		}

		if root.kind == "check" : Path {
			width: 16px;
			height: 16px;
			viewbox-width: 16;
			viewbox-height: 16;
			stroke: root.tint;
			stroke-width: 1.7px;
			fill: transparent;
			commands: "M 2.8 8.4 L 6.4 12 L 13.2 4.2";
		}
	}

	component ThemedButton inherits Rectangle {
		in property <string> label;
		in property <string> icon;
		in property <color> icon-override: #00000000;
		in property <bool> classic: false;
		in property <bool> primary: false;
		in property <bool> danger: false;
		in property <bool> enabled: true;
		in property <bool> badge-dot: false;
		callback clicked();

		height: root.classic ? 26px : 32px;
		min-width: root.label == "" ? (root.classic ? 28px : 32px) : 0px;
		border-radius: root.classic ? 2px : 6px;
		border-width: 1px;

		property <bool> hovered: ta.has-hover && root.enabled;
		property <bool> pressed: ta.pressed && root.enabled;

		background: !root.enabled
			? (root.classic ? #e6e6e6 : #1b1d22)
			: root.classic
				? (root.primary
					? (root.pressed ? #165296 : root.hovered ? #1c6bc4 : #195fb0)
					: (root.pressed ? #d4d4d4 : root.hovered ? #e4ecf7 : #f7f7f7))
				: (root.primary
					? (root.pressed ? #1c633c : root.hovered ? #298c56 : #237a4b)
					: root.danger
						? (root.pressed ? #4a2024 : root.hovered ? #3b1c20 : #22252c)
						: (root.pressed ? #1d2026 : root.hovered ? #2a2e37 : #22252c));

		border-color: !root.enabled
			? (root.classic ? #cccccc : #262930)
			: root.classic
				? (root.primary ? #124987 : root.hovered ? #7f9db9 : #adadad)
				: (root.primary ? #2e9960 : root.danger && root.hovered ? #7a333a : #323640);

		property <color> fg: !root.enabled
			? (root.classic ? #999999 : #5e6470)
			: root.classic
				? (root.primary ? #ffffff : #1a1a1a)
				: (root.primary ? #f5f7fa : root.danger && root.hovered ? #f28b8b : #eceef2);

		HorizontalLayout {
			padding-left: root.label == "" ? (root.classic ? 6px : 8px) : (root.classic ? 8px : 12px);
			padding-right: root.label == "" ? (root.classic ? 6px : 8px) : (root.classic ? 8px : 12px);
			spacing: 6px;
			alignment: center;

			if root.icon != "" : VerticalLayout {
				alignment: center;
				VectorIcon {
					kind: root.icon;
					tint: !root.enabled ? root.fg : (root.icon-override.alpha > 0 ? root.icon-override : root.fg);
				}
			}

			if root.label != "" : Text {
				text: root.label;
				color: root.fg;
				font-size: 12px;
				font-weight: root.primary ? 600 : 500;
				vertical-alignment: center;
				overflow: clip;
			}
		}

		if root.badge-dot && !root.classic : Rectangle {
			x: parent.width - 9px;
			y: 4px;
			width: 6px;
			height: 6px;
			border-radius: 3px;
			background: #e5a93b;
		}

		ta := TouchArea {
			enabled: root.enabled;
			mouse-cursor: root.enabled ? pointer : default;
			clicked => { root.clicked(); }
		}
	}

	component ThemedInput inherits Rectangle {
		in-out property <string> text;
		in property <string> placeholder;
		in property <bool> classic: false;
		in property <bool> is-password: false;
		in property <bool> leading-search: false;
		in property <bool> clearable: false;
		callback edited(string);
		callback accepted();
		callback cleared();

		public function focus-input() {
			inp.focus();
		}

		height: root.classic ? 24px : 32px;
		border-radius: root.classic ? 2px : 6px;
		border-width: 1px;
		background: root.classic ? #ffffff : #141518;
		border-color: inp.has-focus
			? (root.classic ? #005fb8 : #38a169)
			: (root.classic ? #7f9db9 : #2c303a);
		clip: true;

		HorizontalLayout {
			padding-left: root.classic ? 6px : 10px;
			padding-right: root.classic ? 6px : 8px;
			spacing: 6px;

			if root.leading-search : VerticalLayout {
				alignment: center;
				VectorIcon {
					kind: "search";
					tint: root.classic ? #666666 : #858c99;
				}
			}

			Rectangle {
				horizontal-stretch: 1;
				clip: true;

				if root.text == "" : Text {
					width: 100%;
					height: 100%;
					text: root.placeholder;
					color: root.classic ? #6e6e6e : #7d8491;
					font-size: 12px;
					vertical-alignment: center;
					overflow: elide;
				}

				inp := TextInput {
					width: 100%;
					height: 100%;
					text <=> root.text;
					color: root.classic ? #111111 : #eceef2;
					selection-background-color: root.classic ? #0066cc : #2b6e48;
					selection-foreground-color: #ffffff;
					font-size: 12px;
					vertical-alignment: center;
					single-line: true;
					input-type: root.is-password ? InputType.password : InputType.text;
					edited => { root.edited(self.text); }
					accepted => { root.accepted(); }
				}
			}

			if root.clearable && root.text != "" : Rectangle {
				width: 18px;
				background: transparent;
				VerticalLayout {
					alignment: center;
					VectorIcon {
						kind: "close";
						tint: clr-ta.has-hover ? (root.classic ? #111111 : #eceef2) : (root.classic ? #666666 : #858c99);
					}
				}
				clr-ta := TouchArea {
					mouse-cursor: pointer;
					clicked => { root.cleared(); }
				}
			}
		}
	}

	component SortHeaderCell inherits Rectangle {
		in property <string> label;
		in property <int> col-id;
		in property <int> active-col;
		in property <bool> sort-asc;
		in property <bool> classic: false;
		in property <bool> align-right: false;
		in property <bool> right-divider: false;
		callback clicked();

		background: ta.has-hover
			? (root.classic ? #e3eaf2 : #252932)
			: transparent;

		HorizontalLayout {
			padding-left: root.classic ? 6px : 10px;
			padding-right: root.classic ? 6px : 10px;
			spacing: 4px;
			alignment: root.align-right ? end : start;

			Text {
				text: root.label;
				color: root.classic
					? #1a1a1a
					: (root.active-col == root.col-id ? #eceef2 : #a0a6b2);
				font-size: 12px;
				font-weight: root.classic ? 400 : 500;
				vertical-alignment: center;
				overflow: elide;
			}

			if root.active-col == root.col-id : VerticalLayout {
				alignment: center;
				Path {
					width: 8px;
					height: 8px;
					viewbox-width: 8;
					viewbox-height: 8;
					fill: root.classic ? #195fb0 : #4cc38a;
					commands: root.sort-asc ? "M 4 1.5 L 7 6.5 L 1 6.5 Z" : "M 1 1.5 L 7 1.5 L 4 6.5 Z";
				}
			}
		}

		if root.right-divider : Rectangle {
			x: parent.width - 1px;
			width: 1px;
			height: 100%;
			background: root.classic ? #d5d5d5 : #282b33;
		}

		ta := TouchArea {
			mouse-cursor: pointer;
			clicked => { root.clicked(); }
		}
	}

	component CheckOption inherits Rectangle {
		in-out property <bool> checked;
		in property <string> label;
		in property <bool> classic: false;
		height: 24px;
		background: transparent;

		HorizontalLayout {
			spacing: 8px;
			alignment: start;

			VerticalLayout {
				alignment: center;
				Rectangle {
					width: 16px;
					height: 16px;
					border-radius: root.classic ? 2px : 4px;
					border-width: 1px;
					border-color: root.checked
						? (root.classic ? #195fb0 : #38a169)
						: (root.classic ? #7f9db9 : #3a3f4b);
					background: root.checked
						? (root.classic ? #195fb0 : #237a4b)
						: (root.classic ? #ffffff : #141518);

					if root.checked : VectorIcon {
						kind: "check";
						tint: #ffffff;
					}
				}
			}

			Text {
				text: root.label;
				color: root.classic ? #1a1a1a : #a0a6b2;
				font-size: 12px;
				vertical-alignment: center;
			}
		}

		TouchArea {
			mouse-cursor: pointer;
			clicked => { root.checked = !root.checked; }
		}
	}

	component ScrollArea inherits Rectangle {
		in property <bool> classic: false;
		clip: true;
		background: transparent;

		flick := Flickable {
			width: 100%;
			height: 100%;
			interactive: true;

			VerticalLayout {
				alignment: start;
				@children
			}
		}

		if flick.content-height > flick.height : Rectangle {
			x: parent.width - (root.classic ? 7px : 6px);
			y: 2px + (parent.height - 4px - self.height) * (-flick.content-y / Math.max(1px, flick.content-height - flick.height));
			width: root.classic ? 5px : 4px;
			height: Math.max(24px, (parent.height - 4px) * (flick.height / Math.max(1px, flick.content-height)));
			border-radius: root.classic ? 0px : 2px;
			background: root.classic ? #a8b6c6 : #383d4a;
		}
	}

	export component Launcher inherits Window {
		title: root.classic ? "SA-MP 0.3.7 — sampDE" : "sampDE";
		preferred-width: 980px;
		preferred-height: 620px;
		min-width: 780px;
		min-height: 500px;
		background: root.classic ? #f0f0f0 : #141517;

		in-out property <bool> classic: false;
		in-out property <string> nick;
		in-out property <string> filter-text;
		in property <int> sort-col: 0;
		in property <bool> sort-asc: true;
		in property <bool> refreshing: false;

		in property <[ServerRow]> servers;
		in property <int> selected-id: -1;
		in property <int> total-servers: 0;
		in property <int> total-players: 0;

		in property <bool> has-selection: false;
		in property <string> sel-hostname;
		in property <string> sel-address;
		in property <string> sel-players;
		in property <string> sel-ping;
		in property <int> sel-ping-tier: 0;
		in property <string> sel-gamemode;
		in property <string> sel-language;
		in property <bool> sel-passworded: false;
		in property <bool> sel-has-saved-password: false;
		in property <bool> sel-online: false;
		in property <[PlayerRow]> sel-player-rows;
		in property <string> sel-players-empty-hint: "No players online";
		in property <[RuleRow]> sel-rule-rows;
		in property <string> sel-rules-empty-hint: "No rules reported";

		in property <string> status-text: "Ready";
		in property <bool> status-is-error: false;
		in property <bool> game-valid: false;
		in property <bool> can-browse-folder: true;

		// 0 = none, 1 = add server, 2 = edit server, 3 = password prompt, 4 = settings
		in-out property <int> modal-kind: 0;
		in-out property <string> server-input-address;
		in-out property <string> server-input-password;
		in-out property <bool> server-show-password: false;
		in property <string> modal-error;

		in property <string> prompt-server-title;
		in property <string> prompt-server-address;
		in-out property <string> prompt-password;
		in-out property <bool> prompt-save-password: true;

		in-out property <string> settings-game-path;
		in property <bool> settings-game-valid: false;
		in property <string> settings-game-hint;

		callback nick-edited(string);
		callback filter-edited(string);
		callback clear-filter();
		callback toggle-sort(int);
		callback select-server(int);
		callback connect-selected();
		callback connect-server(int);
		callback refresh-all();
		callback open-add-server();
		callback open-edit-server();
		callback remove-selected();
		callback submit-server-modal();
		callback submit-password-prompt();
		callback open-settings();
		callback settings-game-edited(string);
		callback browse-game-folder();
		callback select-theme(bool);
		callback close-modal();

		FocusScope {
			width: 100%;
			height: 100%;
			key-pressed(event) => {
				if (event.text == Key.Escape && root.modal-kind != 0) {
					root.close-modal();
					return accept;
				}
				if (event.text == Key.F5 && root.modal-kind == 0) {
					root.refresh-all();
					return accept;
				}
				return reject;
			}

			// ================================================================
			// MODERN THEME (Default — Clean Native Desktop Layout)
			// ================================================================
			if !root.classic : VerticalLayout {
				width: 100%;
				height: 100%;

				// Top Header Bar
				Rectangle {
					height: 52px;
					background: #1b1d21;

					HorizontalLayout {
						padding-left: 16px;
						padding-right: 16px;
						spacing: 10px;

						// Wordmark
						HorizontalLayout {
							spacing: 8px;
							VerticalLayout {
								alignment: center;
								Rectangle {
									width: 24px;
									height: 24px;
									border-radius: 6px;
									background: #237a4b;
									VerticalLayout {
										alignment: center;
										HorizontalLayout {
											alignment: center;
											VectorIcon { kind: "play"; tint: #f5f7fa; }
										}
									}
								}
							}
							Text {
								text: "sampDE";
								color: #eceef2;
								font-size: 15px;
								font-weight: 600;
								vertical-alignment: center;
							}
							Text {
								text: "0.3.7-R5";
								color: #7d8491;
								font-size: 12px;
								vertical-alignment: center;
							}
						}

						Rectangle { width: 4px; }

						// Filter Input
						VerticalLayout {
							alignment: center;
							horizontal-stretch: 1;
							min-width: 132px;
							max-width: 216px;
							ThemedInput {
								width: 100%;
								text <=> root.filter-text;
								placeholder: "Filter servers...";
								leading-search: true;
								clearable: true;
								edited(v) => { root.filter-edited(v); }
								cleared => { root.clear-filter(); }
							}
						}

						// Server list actions
						VerticalLayout {
							alignment: center;
							ThemedButton {
								icon: "plus";
								label: "Add Server";
								clicked => { root.open-add-server(); }
							}
						}

						VerticalLayout {
							alignment: center;
							ThemedButton {
								icon: "refresh";
								label: root.refreshing ? "Refreshing" : "Refresh";
								enabled: root.total-servers > 0;
								clicked => { root.refresh-all(); }
							}
						}

						Rectangle { horizontal-stretch: 2; }

						// Nickname + Settings
						Text {
							text: "Nickname";
							color: #a0a6b2;
							font-size: 12px;
							vertical-alignment: center;
						}

						VerticalLayout {
							alignment: center;
							ThemedInput {
								width: 168px;
								text <=> root.nick;
								placeholder: "Player_Name";
								edited(v) => { root.nick-edited(v); }
								accepted => { root.connect-selected(); }
							}
						}

						VerticalLayout {
							alignment: center;
							ThemedButton {
								icon: "settings";
								label: "Settings";
								badge-dot: !root.game-valid;
								clicked => { root.open-settings(); }
							}
						}
					}

					Rectangle {
						y: parent.height - 1px;
						width: 100%;
						height: 1px;
						background: #282b33;
					}
				}

				// Main Workspace Split
				HorizontalLayout {
					vertical-stretch: 1;
					padding: 12px;
					spacing: 12px;

					// Left: Favourites Server Table
					Rectangle {
						horizontal-stretch: 1;
						background: #181a1e;
						border-radius: 8px;
						border-width: 1px;
						border-color: #282b33;
						clip: true;

						VerticalLayout {
							// Column Headers
							Rectangle {
								height: 34px;
								background: #1e2026;

								HorizontalLayout {
									Rectangle {
										width: 32px;
										VerticalLayout {
											alignment: center;
											HorizontalLayout {
												alignment: center;
												VectorIcon { kind: "lock"; tint: #7d8491; }
											}
										}
									}

									SortHeaderCell {
										horizontal-stretch: 1;
										label: "Server";
										col-id: 1;
										active-col: root.sort-col;
										sort-asc: root.sort-asc;
										clicked => { root.toggle-sort(1); }
									}

									SortHeaderCell {
										width: 84px;
										label: "Players";
										col-id: 2;
										active-col: root.sort-col;
										sort-asc: root.sort-asc;
										align-right: true;
										clicked => { root.toggle-sort(2); }
									}

									SortHeaderCell {
										width: 72px;
										label: "Ping";
										col-id: 3;
										active-col: root.sort-col;
										sort-asc: root.sort-asc;
										align-right: true;
										clicked => { root.toggle-sort(3); }
									}

									SortHeaderCell {
										width: 132px;
										label: "Mode";
										col-id: 4;
										active-col: root.sort-col;
										sort-asc: root.sort-asc;
										clicked => { root.toggle-sort(4); }
									}

									SortHeaderCell {
										width: 88px;
										label: "Language";
										col-id: 5;
										active-col: root.sort-col;
										sort-asc: root.sort-asc;
										clicked => { root.toggle-sort(5); }
									}
								}

								Rectangle {
									y: parent.height - 1px;
									width: 100%;
									height: 1px;
									background: #282b33;
								}
							}

							// Empty state vs rows
							if root.servers.length == 0 : Rectangle {
								vertical-stretch: 1;

								VerticalLayout {
									alignment: center;
									spacing: 8px;
									padding: 24px;

									Text {
										text: root.total-servers == 0 ? "No favourite servers yet" : "No matching servers";
										color: #eceef2;
										font-size: 15px;
										font-weight: 600;
										horizontal-alignment: center;
									}

									Text {
										text: root.total-servers == 0
											? "Add a SA-MP or open.mp server address (host:port) to view live players, rules, and ping"
											: "No saved servers match the current filter";
										color: #858c99;
										font-size: 12px;
										horizontal-alignment: center;
									}

									HorizontalLayout {
										alignment: center;
										padding-top: 8px;
										ThemedButton {
											primary: root.total-servers == 0;
											icon: root.total-servers == 0 ? "plus" : "close";
											label: root.total-servers == 0 ? "Add Server" : "Clear Filter";
											clicked => {
												if (root.total-servers == 0) {
													root.open-add-server();
												} else {
													root.clear-filter();
												}
											}
										}
									}
								}
							}

							if root.servers.length > 0 : ScrollArea {
								vertical-stretch: 1;
								for srv in root.servers : Rectangle {
									height: 36px;
									property <bool> is-selected: srv.id == root.selected-id;
									background: self.is-selected
										? #222d27
										: row-ta.has-hover ? #1e2128 : transparent;

									HorizontalLayout {
										// Status / Lock indicator
										Rectangle {
											width: 32px;
											if srv.passworded : VerticalLayout {
												alignment: center;
												HorizontalLayout {
													alignment: center;
													VectorIcon {
														kind: "lock";
														tint: srv.has-saved-password ? #4cc38a : #e5a93b;
													}
												}
											}
											if !srv.passworded : VerticalLayout {
												alignment: center;
												HorizontalLayout {
													alignment: center;
													Rectangle {
														width: 7px;
														height: 7px;
														border-radius: 4px;
														background: srv.online ? #4cc38a : (srv.querying ? #858c99 : #454a56);
													}
												}
											}
										}

										// Server hostname
										Rectangle {
											horizontal-stretch: 1;
											clip: true;
											HorizontalLayout {
												padding-left: 10px;
												padding-right: 10px;
												Text {
													text: srv.hostname;
													color: srv.online ? #eceef2 : #a0a6b2;
													font-size: 13px;
													font-weight: self.text != srv.address ? 500 : 400;
													vertical-alignment: center;
													overflow: elide;
												}
											}
										}

										// Players
										Rectangle {
											width: 84px;
											HorizontalLayout {
												padding-left: 10px;
												padding-right: 10px;
												alignment: end;
												Text {
													text: srv.players-text;
													color: srv.online ? #eceef2 : #7d8491;
													font-size: 12px;
													vertical-alignment: center;
												}
											}
										}

										// Ping
										Rectangle {
											width: 72px;
											HorizontalLayout {
												padding-left: 10px;
												padding-right: 10px;
												alignment: end;
												Text {
													text: srv.ping-text;
													color: srv.ping-tier == 1 ? #4cc38a
														: srv.ping-tier == 2 ? #e5a93b
														: srv.ping-tier == 3 ? #f07575
														: #7d8491;
													font-size: 12px;
													vertical-alignment: center;
												}
											}
										}

										// Mode
										Rectangle {
											width: 132px;
											clip: true;
											HorizontalLayout {
												padding-left: 10px;
												padding-right: 10px;
												Text {
													text: srv.gamemode;
													color: #a0a6b2;
													font-size: 12px;
													vertical-alignment: center;
													overflow: elide;
												}
											}
										}

										// Language
										Rectangle {
											width: 88px;
											clip: true;
											HorizontalLayout {
												padding-left: 10px;
												padding-right: 10px;
												Text {
													text: srv.language;
													color: #a0a6b2;
													font-size: 12px;
													vertical-alignment: center;
													overflow: elide;
												}
											}
										}
									}

									Rectangle {
										y: parent.height - 1px;
										width: 100%;
										height: 1px;
										background: (srv.id == root.selected-id) ? #324a3c : #20232a;
									}

									row-ta := TouchArea {
										mouse-cursor: pointer;
										clicked => { root.select-server(srv.id); }
										double-clicked => { root.connect-server(srv.id); }
									}
								}
							}
						}
					}

					// Right: Selected Server Inspector
					Rectangle {
						width: 316px;
						background: #181a1e;
						border-radius: 8px;
						border-width: 1px;
						border-color: #282b33;
						clip: true;

						if !root.has-selection : VerticalLayout {
							alignment: center;
							padding: 24px;
							spacing: 6px;

							Text {
								text: "No server selected";
								color: #eceef2;
								font-size: 14px;
								font-weight: 500;
								horizontal-alignment: center;
							}
							Text {
								text: "Select a server from your favourites to inspect players, rules, and connect";
								color: #858c99;
								font-size: 12px;
								horizontal-alignment: center;
								wrap: word-wrap;
							}
						}

						if root.has-selection : VerticalLayout {
							// Selected server header & primary actions
							Rectangle {
								background: #1b1d22;
								VerticalLayout {
									padding: 12px;
									spacing: 8px;

									Text {
										text: root.sel-hostname;
										color: #eceef2;
										font-size: 14px;
										font-weight: 600;
										overflow: elide;
									}

									HorizontalLayout {
										spacing: 8px;
										Text {
											text: root.sel-address;
											color: #858c99;
											font-size: 12px;
											vertical-alignment: center;
											overflow: elide;
										}
										Rectangle { horizontal-stretch: 1; }
										if root.sel-passworded : Text {
											text: root.sel-has-saved-password ? "Password saved" : "Password required";
											color: root.sel-has-saved-password ? #4cc38a : #e5a93b;
											font-size: 11px;
											vertical-alignment: center;
										}
									}

									// Plain aligned stats row
									HorizontalLayout {
										spacing: 12px;
										VerticalLayout {
											horizontal-stretch: 1;
											spacing: 2px;
											Text { text: "Players"; color: #7d8491; font-size: 11px; }
											Text { text: root.sel-players; color: #eceef2; font-size: 12px; font-weight: 500; }
										}
										VerticalLayout {
											horizontal-stretch: 1;
											spacing: 2px;
											Text { text: "Ping"; color: #7d8491; font-size: 11px; }
											Text {
												text: root.sel-ping;
												color: root.sel-ping-tier == 1 ? #4cc38a
													: root.sel-ping-tier == 2 ? #e5a93b
													: root.sel-ping-tier == 3 ? #f07575
													: #a0a6b2;
												font-size: 12px;
												font-weight: 500;
											}
										}
										VerticalLayout {
											horizontal-stretch: 2;
											spacing: 2px;
											Text { text: "Mode"; color: #7d8491; font-size: 11px; }
											Text {
												text: root.sel-gamemode != "" ? root.sel-gamemode : "—";
												color: #eceef2;
												font-size: 12px;
												font-weight: 500;
												overflow: elide;
											}
										}
									}

									// Action row
									HorizontalLayout {
										spacing: 8px;
										padding-top: 2px;

										ThemedButton {
											horizontal-stretch: 1;
											primary: true;
											icon: "play";
											label: "Connect";
											clicked => { root.connect-selected(); }
										}

										ThemedButton {
											icon: "edit";
											label: "Edit";
											clicked => { root.open-edit-server(); }
										}

										ThemedButton {
											icon: "trash";
											danger: true;
											clicked => { root.remove-selected(); }
										}
									}
								}

								Rectangle {
									y: parent.height - 1px;
									width: 100%;
									height: 1px;
									background: #282b33;
								}
							}

							// Players Panel
							VerticalLayout {
								vertical-stretch: 1;

								Rectangle {
									height: 28px;
									background: #1e2026;
									HorizontalLayout {
										padding-left: 12px;
										padding-right: 12px;
										Text {
											horizontal-stretch: 1;
											text: "Players";
											color: #a0a6b2;
											font-size: 12px;
											font-weight: 500;
											vertical-alignment: center;
										}
										Text {
											width: 60px;
											text: "Score";
											color: #a0a6b2;
											font-size: 12px;
											font-weight: 500;
											horizontal-alignment: right;
											vertical-alignment: center;
										}
									}
									Rectangle {
										y: parent.height - 1px;
										width: 100%;
										height: 1px;
										background: #282b33;
									}
								}

								if root.sel-player-rows.length == 0 : Rectangle {
									vertical-stretch: 1;
									VerticalLayout {
										alignment: center;
										padding: 12px;
										Text {
											text: root.sel-players-empty-hint;
											color: #7d8491;
											font-size: 12px;
											horizontal-alignment: center;
											wrap: word-wrap;
										}
									}
								}

								if root.sel-player-rows.length > 0 : ScrollArea {
									vertical-stretch: 1;
									for plr in root.sel-player-rows : Rectangle {
										height: 24px;
										HorizontalLayout {
											padding-left: 12px;
											padding-right: 12px;
											Text {
												horizontal-stretch: 1;
												text: plr.name;
												color: #eceef2;
												font-size: 12px;
												vertical-alignment: center;
												overflow: elide;
											}
											Text {
												width: 60px;
												text: plr.score;
												color: #a0a6b2;
												font-size: 12px;
												horizontal-alignment: right;
												vertical-alignment: center;
											}
										}
										Rectangle {
											y: parent.height - 1px;
											width: 100%;
											height: 1px;
											background: #1f2229;
										}
									}
								}
							}

							// Rules Panel
							VerticalLayout {
								vertical-stretch: 1;

								Rectangle {
									height: 29px;
									background: #1e2026;
									Rectangle {
										y: 0px;
										width: 100%;
										height: 1px;
										background: #282b33;
									}
									HorizontalLayout {
										padding-left: 12px;
										padding-right: 12px;
										spacing: 8px;
										Text {
											width: 100px;
											text: "Rule";
											color: #a0a6b2;
											font-size: 12px;
											font-weight: 500;
											vertical-alignment: center;
										}
										Text {
											horizontal-stretch: 1;
											text: "Value";
											color: #a0a6b2;
											font-size: 12px;
											font-weight: 500;
											vertical-alignment: center;
										}
									}
									Rectangle {
										y: parent.height - 1px;
										width: 100%;
										height: 1px;
										background: #282b33;
									}
								}

								if root.sel-rule-rows.length == 0 : Rectangle {
									vertical-stretch: 1;
									VerticalLayout {
										alignment: center;
										padding: 12px;
										Text {
											text: root.sel-rules-empty-hint;
											color: #7d8491;
											font-size: 12px;
											horizontal-alignment: center;
											wrap: word-wrap;
										}
									}
								}

								if root.sel-rule-rows.length > 0 : ScrollArea {
									vertical-stretch: 1;
									for rl in root.sel-rule-rows : Rectangle {
										height: 24px;
										HorizontalLayout {
											padding-left: 12px;
											padding-right: 12px;
											spacing: 8px;
											Text {
												width: 100px;
												text: rl.name;
												color: #a0a6b2;
												font-size: 12px;
												vertical-alignment: center;
												overflow: elide;
											}
											Text {
												horizontal-stretch: 1;
												text: rl.value;
												color: #eceef2;
												font-size: 12px;
												vertical-alignment: center;
												overflow: elide;
											}
										}
										Rectangle {
											y: parent.height - 1px;
											width: 100%;
											height: 1px;
											background: #1f2229;
										}
									}
								}
							}
						}
					}
				}

				// Bottom Status Bar
				Rectangle {
					height: 28px;
					background: #1b1d21;

					Rectangle {
						y: 0px;
						width: 100%;
						height: 1px;
						background: #282b33;
					}

					HorizontalLayout {
						padding-left: 16px;
						padding-right: 16px;
						spacing: 12px;

						Text {
							horizontal-stretch: 1;
							text: root.status-text;
							color: root.status-is-error ? #f07575 : #a0a6b2;
							font-size: 12px;
							vertical-alignment: center;
							overflow: elide;
						}

						Text {
							text: root.total-servers + " servers · " + root.total-players + " players";
							color: #7d8491;
							font-size: 12px;
							vertical-alignment: center;
						}

						Text {
							text: "·";
							color: #4d5360;
							font-size: 12px;
							vertical-alignment: center;
						}

						Rectangle {
							width: game-status-txt.preferred-width;
							background: transparent;
							game-status-txt := Text {
								text: root.game-valid ? "SanAndreas.exe ready" : "Set game folder";
								color: root.game-valid ? #4cc38a : #e5a93b;
								font-size: 12px;
								vertical-alignment: center;
							}
							TouchArea {
								mouse-cursor: pointer;
								clicked => { root.open-settings(); }
							}
						}
					}
				}
			}

			// ================================================================
			// CLASSIC THEME (SA-MP 0.3.7 Server Browser Replica)
			// ================================================================
			if root.classic : VerticalLayout {
				width: 100%;
				height: 100%;

				// Classic Win32 Menu Strip
				Rectangle {
					height: 24px;
					background: #f7f7f7;

					HorizontalLayout {
						padding-left: 6px;
						padding-right: 6px;
						spacing: 2px;
						alignment: start;

						for item[idx] in ["Connect", "Add Server", "Server Properties", "Delete Server", "Refresh List", "Settings"] : Rectangle {
							property <bool> item-enabled: (idx != 0 && idx != 2 && idx != 3) || root.has-selection;
							width: menu-txt.preferred-width + 16px;
							background: menu-ta.has-hover && self.item-enabled ? #dce8f6 : transparent;
							menu-txt := Text {
								width: 100%;
								height: 100%;
								text: item;
								color: parent.item-enabled ? #1a1a1a : #999999;
								font-size: 12px;
								horizontal-alignment: center;
								vertical-alignment: center;
							}
							menu-ta := TouchArea {
								enabled: parent.item-enabled;
								clicked => {
									if (idx == 0) { root.connect-selected(); }
									if (idx == 1) { root.open-add-server(); }
									if (idx == 2) { root.open-edit-server(); }
									if (idx == 3) { root.remove-selected(); }
									if (idx == 4) { root.refresh-all(); }
									if (idx == 5) { root.open-settings(); }
								}
							}
						}
					}

					Rectangle {
						y: parent.height - 1px;
						width: 100%;
						height: 1px;
						background: #d6d6d6;
					}
				}

				// Classic SA-MP Icon Toolbar + Right-aligned Name: Input
				Rectangle {
					height: 36px;
					background: #ececec;

					HorizontalLayout {
						padding-left: 8px;
						padding-right: 8px;
						spacing: 4px;

						VerticalLayout {
							alignment: center;
							ThemedButton {
								classic: true;
								icon: "play";
								icon-override: #1e8e2a;
								label: "Connect";
								enabled: root.has-selection;
								clicked => { root.connect-selected(); }
							}
						}

						VerticalLayout {
							alignment: center;
							Rectangle { width: 1px; height: 20px; background: #c6c6c6; }
						}

						VerticalLayout {
							alignment: center;
							ThemedButton {
								classic: true;
								icon: "plus";
								icon-override: #d96b16;
								label: "Add";
								clicked => { root.open-add-server(); }
							}
						}

						VerticalLayout {
							alignment: center;
							ThemedButton {
								classic: true;
								icon: "edit";
								icon-override: #195fb0;
								label: "Properties";
								enabled: root.has-selection;
								clicked => { root.open-edit-server(); }
							}
						}

						VerticalLayout {
							alignment: center;
							ThemedButton {
								classic: true;
								icon: "close";
								icon-override: #c42b1c;
								label: "Remove";
								enabled: root.has-selection;
								clicked => { root.remove-selected(); }
							}
						}

						VerticalLayout {
							alignment: center;
							Rectangle { width: 1px; height: 20px; background: #c6c6c6; }
						}

						VerticalLayout {
							alignment: center;
							ThemedButton {
								classic: true;
								icon: "refresh";
								icon-override: #195fb0;
								label: root.refreshing ? "Refreshing..." : "Refresh";
								enabled: root.total-servers > 0;
								clicked => { root.refresh-all(); }
							}
						}

						VerticalLayout {
							alignment: center;
							ThemedButton {
								classic: true;
								icon: "settings";
								icon-override: #444444;
								label: "Settings";
								badge-dot: !root.game-valid;
								clicked => { root.open-settings(); }
							}
						}

						Rectangle { horizontal-stretch: 1; }

						Text {
							text: "Name:";
							color: #111111;
							font-size: 12px;
							vertical-alignment: center;
						}

						VerticalLayout {
							alignment: center;
							ThemedInput {
								classic: true;
								width: 164px;
								text <=> root.nick;
								placeholder: "Player_Name";
								edited(v) => { root.nick-edited(v); }
								accepted => { root.connect-selected(); }
							}
						}
					}

					Rectangle {
						y: parent.height - 1px;
						width: 100%;
						height: 1px;
						background: #c4c4c4;
					}
				}

				// Classic Main Split: Server Table + Favorites Tab (left) | Players + Rules (right)
				HorizontalLayout {
					vertical-stretch: 1;
					padding-left: 6px;
					padding-right: 6px;
					padding-top: 6px;
					spacing: 6px;

					// Left: Server ListView + Bottom Tab Strip
					VerticalLayout {
						horizontal-stretch: 1;

						Rectangle {
							vertical-stretch: 1;
							background: #ffffff;
							border-width: 1px;
							border-color: #7f9db9;
							clip: true;

							VerticalLayout {
								// Classic Column Header
								Rectangle {
									height: 24px;
									background: #f0f0f0;

									HorizontalLayout {
										Rectangle {
											width: 26px;
											VerticalLayout {
												alignment: center;
												HorizontalLayout {
													alignment: center;
													VectorIcon { kind: "lock"; tint: #555555; }
												}
											}
											Rectangle {
												x: parent.width - 1px;
												width: 1px;
												height: 100%;
												background: #d5d5d5;
											}
										}

										SortHeaderCell {
											classic: true;
											horizontal-stretch: 1;
											label: "Host Name";
											col-id: 1;
											active-col: root.sort-col;
											sort-asc: root.sort-asc;
											right-divider: true;
											clicked => { root.toggle-sort(1); }
										}

										SortHeaderCell {
											classic: true;
											width: 76px;
											label: "Players";
											col-id: 2;
											active-col: root.sort-col;
											sort-asc: root.sort-asc;
											align-right: true;
											right-divider: true;
											clicked => { root.toggle-sort(2); }
										}

										SortHeaderCell {
											classic: true;
											width: 60px;
											label: "Ping";
											col-id: 3;
											active-col: root.sort-col;
											sort-asc: root.sort-asc;
											align-right: true;
											right-divider: true;
											clicked => { root.toggle-sort(3); }
										}

										SortHeaderCell {
											classic: true;
											width: 128px;
											label: "Mode";
											col-id: 4;
											active-col: root.sort-col;
											sort-asc: root.sort-asc;
											right-divider: true;
											clicked => { root.toggle-sort(4); }
										}

										SortHeaderCell {
											classic: true;
											width: 84px;
											label: "Language";
											col-id: 5;
											active-col: root.sort-col;
											sort-asc: root.sort-asc;
											clicked => { root.toggle-sort(5); }
										}
									}

									Rectangle {
										y: parent.height - 1px;
										width: 100%;
										height: 1px;
										background: #c8c8c8;
									}
								}

								if root.servers.length == 0 : Rectangle {
									vertical-stretch: 1;
									VerticalLayout {
										alignment: center;
										spacing: 8px;
										Text {
											text: root.total-servers == 0
												? "Favorites list is empty. Click Add to add a server."
												: "No servers match the filter.";
											color: #555555;
											font-size: 12px;
											horizontal-alignment: center;
										}
										HorizontalLayout {
											alignment: center;
											ThemedButton {
												classic: true;
												primary: root.total-servers == 0;
												label: root.total-servers == 0 ? "Add Server..." : "Clear Filter";
												clicked => {
													if (root.total-servers == 0) {
														root.open-add-server();
													} else {
														root.clear-filter();
													}
												}
											}
										}
									}
								}

								if root.servers.length > 0 : ScrollArea {
									classic: true;
									vertical-stretch: 1;
									for srv[idx] in root.servers : Rectangle {
										height: 22px;
										property <bool> is-selected: srv.id == root.selected-id;
										background: self.is-selected
											? #0066cc
											: (Math.mod(idx, 2) == 1 ? #f7f9fc : #ffffff);

										property <color> row-fg: self.is-selected ? #ffffff : (srv.online ? #111111 : #666666);

										HorizontalLayout {
											Rectangle {
												width: 26px;
												VerticalLayout {
													alignment: center;
													HorizontalLayout {
														alignment: center;
														VectorIcon {
															kind: srv.passworded ? "lock" : "unlock";
															tint: (srv.id == root.selected-id)
																? #ffffff
																: (srv.passworded ? #c42b1c : (srv.online ? #1e8e2a : #999999));
														}
													}
												}
											}

											Rectangle {
												horizontal-stretch: 1;
												clip: true;
												HorizontalLayout {
													padding-left: 6px;
													padding-right: 6px;
													Text {
														text: srv.hostname;
														color: row-fg;
														font-size: 12px;
														vertical-alignment: center;
														overflow: elide;
													}
												}
											}

											Rectangle {
												width: 76px;
												HorizontalLayout {
													padding-left: 6px;
													padding-right: 6px;
													alignment: end;
													Text {
														text: srv.players-text;
														color: row-fg;
														font-size: 12px;
														vertical-alignment: center;
													}
												}
											}

											Rectangle {
												width: 60px;
												HorizontalLayout {
													padding-left: 6px;
													padding-right: 6px;
													alignment: end;
													Text {
														text: srv.ping-text;
														color: row-fg;
														font-size: 12px;
														vertical-alignment: center;
													}
												}
											}

											Rectangle {
												width: 128px;
												clip: true;
												HorizontalLayout {
													padding-left: 6px;
													padding-right: 6px;
													Text {
														text: srv.gamemode;
														color: row-fg;
														font-size: 12px;
														vertical-alignment: center;
														overflow: elide;
													}
												}
											}

											Rectangle {
												width: 84px;
												clip: true;
												HorizontalLayout {
													padding-left: 6px;
													padding-right: 6px;
													Text {
														text: srv.language;
														color: row-fg;
														font-size: 12px;
														vertical-alignment: center;
														overflow: elide;
													}
												}
											}
										}

										TouchArea {
											clicked => { root.select-server(srv.id); }
											double-clicked => { root.connect-server(srv.id); }
										}
									}
								}
							}
						}

						// Classic SA-MP Bottom Tab Strip ("Favorites")
						HorizontalLayout {
							height: 24px;
							alignment: start;

							Rectangle {
								width: 92px;
								height: 24px;
								y: -1px;
								background: #ffffff;
								border-width: 1px;
								border-color: #7f9db9;

								// Cover top border seam so tab joins listview seamlessly
								Rectangle {
									x: 1px;
									y: 0px;
									width: parent.width - 2px;
									height: 2px;
									background: #ffffff;
								}

								HorizontalLayout {
									alignment: center;
									spacing: 4px;
									Text {
										text: "Favorites";
										color: #111111;
										font-size: 12px;
										font-weight: 500;
										vertical-alignment: center;
									}
								}
							}
						}
					}

					// Right: Stacked Classic Players + Rules ListViews
					VerticalLayout {
						width: 256px;
						spacing: 6px;

						// Players Box
						Rectangle {
							vertical-stretch: 5;
							background: #ffffff;
							border-width: 1px;
							border-color: #7f9db9;
							clip: true;

							VerticalLayout {
								Rectangle {
									height: 24px;
									background: #f0f0f0;
									HorizontalLayout {
										padding-left: 6px;
										padding-right: 6px;
										Text {
											horizontal-stretch: 1;
											text: "Player";
											color: #1a1a1a;
											font-size: 12px;
											vertical-alignment: center;
										}
										Rectangle { width: 1px; height: 100%; background: #d5d5d5; }
										Text {
											width: 58px;
											text: "Score";
											color: #1a1a1a;
											font-size: 12px;
											horizontal-alignment: right;
											vertical-alignment: center;
										}
									}
									Rectangle {
										y: parent.height - 1px;
										width: 100%;
										height: 1px;
										background: #c8c8c8;
									}
								}

								if root.sel-player-rows.length == 0 : Rectangle {
									vertical-stretch: 1;
									VerticalLayout {
										alignment: center;
										padding: 8px;
										Text {
											text: root.has-selection ? root.sel-players-empty-hint : "";
											color: #666666;
											font-size: 11px;
											horizontal-alignment: center;
											wrap: word-wrap;
										}
									}
								}

								if root.sel-player-rows.length > 0 : ScrollArea {
									classic: true;
									vertical-stretch: 1;
									for plr in root.sel-player-rows : Rectangle {
										height: 20px;
										HorizontalLayout {
											padding-left: 6px;
											padding-right: 6px;
											Text {
												horizontal-stretch: 1;
												text: plr.name;
												color: #111111;
												font-size: 12px;
												vertical-alignment: center;
												overflow: elide;
											}
											Text {
												width: 58px;
												text: plr.score;
												color: #111111;
												font-size: 12px;
												horizontal-alignment: right;
												vertical-alignment: center;
											}
										}
									}
								}
							}
						}

						// Rules Box
						Rectangle {
							vertical-stretch: 5;
							background: #ffffff;
							border-width: 1px;
							border-color: #7f9db9;
							clip: true;

							VerticalLayout {
								Rectangle {
									height: 24px;
									background: #f0f0f0;
									HorizontalLayout {
										padding-left: 6px;
										padding-right: 6px;
										Text {
											width: 92px;
											text: "Rule";
											color: #1a1a1a;
											font-size: 12px;
											vertical-alignment: center;
										}
										Rectangle { width: 1px; height: 100%; background: #d5d5d5; }
										Rectangle { width: 6px; }
										Text {
											horizontal-stretch: 1;
											text: "Value";
											color: #1a1a1a;
											font-size: 12px;
											vertical-alignment: center;
										}
									}
									Rectangle {
										y: parent.height - 1px;
										width: 100%;
										height: 1px;
										background: #c8c8c8;
									}
								}

								if root.sel-rule-rows.length == 0 : Rectangle {
									vertical-stretch: 1;
									VerticalLayout {
										alignment: center;
										padding: 8px;
										Text {
											text: root.has-selection ? root.sel-rules-empty-hint : "";
											color: #666666;
											font-size: 11px;
											horizontal-alignment: center;
											wrap: word-wrap;
										}
									}
								}

								if root.sel-rule-rows.length > 0 : ScrollArea {
									classic: true;
									vertical-stretch: 1;
									for rl in root.sel-rule-rows : Rectangle {
										height: 20px;
										HorizontalLayout {
											padding-left: 6px;
											padding-right: 6px;
											Text {
												width: 92px;
												text: rl.name;
												color: #333333;
												font-size: 12px;
												vertical-alignment: center;
												overflow: elide;
											}
											Rectangle { width: 7px; }
											Text {
												horizontal-stretch: 1;
												text: rl.value;
												color: #111111;
												font-size: 12px;
												vertical-alignment: center;
												overflow: elide;
											}
										}
									}
								}
							}
						}
					}
				}

				// Classic Bottom Server Info & Filter Box
				HorizontalLayout {
					padding: 6px;
					spacing: 6px;

					Rectangle {
						height: 50px;
						horizontal-stretch: 1;
						background: #f5f5f5;
						border-width: 1px;
						border-color: #c8c8c8;

						HorizontalLayout {
							padding-left: 10px;
							padding-right: 10px;
							padding-top: 6px;
							padding-bottom: 6px;
							spacing: 16px;

							VerticalLayout {
								horizontal-stretch: 1;
								spacing: 3px;
								alignment: center;

								Text {
									text: root.has-selection
										? "Host Name: " + root.sel-hostname + "   (" + root.sel-address + ")"
										: "Host Name: —";
									color: #111111;
									font-size: 12px;
									overflow: elide;
								}
								Text {
									text: root.has-selection
										? "Players: " + root.sel-players + "   |   Ping: " + root.sel-ping + "   |   Mode: " + (root.sel-gamemode != "" ? root.sel-gamemode : "—")
										: "Select a server to view details or double-click to connect.";
									color: #444444;
									font-size: 12px;
									overflow: elide;
								}
							}

							HorizontalLayout {
								spacing: 6px;
								Text {
									text: "Filter:";
									color: #111111;
									font-size: 12px;
									vertical-alignment: center;
								}
								VerticalLayout {
									alignment: center;
									ThemedInput {
										classic: true;
										width: 180px;
										text <=> root.filter-text;
										placeholder: "Mode / host...";
										clearable: true;
										edited(v) => { root.filter-edited(v); }
										cleared => { root.clear-filter(); }
									}
								}
							}
						}
					}
				}

				// Classic Win32 Status Bar
				Rectangle {
					height: 24px;
					background: #e6e6e6;

					Rectangle {
						y: 0px;
						width: 100%;
						height: 1px;
						background: #c4c4c4;
					}

					HorizontalLayout {
						padding-left: 8px;
						padding-right: 8px;
						spacing: 12px;

						Text {
							horizontal-stretch: 1;
							text: root.status-text;
							color: root.status-is-error ? #b81d13 : #1a1a1a;
							font-size: 12px;
							vertical-alignment: center;
							overflow: elide;
						}

						Text {
							text: "Servers: " + root.total-servers + "  |  Players: " + root.total-players;
							color: #333333;
							font-size: 12px;
							vertical-alignment: center;
						}
					}
				}
			}

			// ================================================================
			// MODAL OVERLAYS (Themed for Modern & Classic)
			// ================================================================
			if root.modal-kind != 0 : Rectangle {
				width: 100%;
				height: 100%;
				background: root.classic ? #00000050 : #00000099;

				TouchArea {
					clicked => { root.close-modal(); }
				}

				// 1 & 2: Add / Edit Server Dialog
				if root.modal-kind == 1 || root.modal-kind == 2 : Rectangle {
					width: 400px;
					height: dialog-add-lay.preferred-height;
					x: (parent.width - self.width) / 2;
					y: (parent.height - self.height) / 2;
					background: root.classic ? #f5f5f5 : #1b1d22;
					border-radius: root.classic ? 3px : 8px;
					border-width: 1px;
					border-color: root.classic ? #888888 : #343844;

					TouchArea {}

					dialog-add-lay := VerticalLayout {
						padding: 20px;
						spacing: 14px;

						Text {
							text: root.modal-kind == 1 ? "Add Server" : "Server Properties";
							color: root.classic ? #111111 : #eceef2;
							font-size: 15px;
							font-weight: 600;
						}

						VerticalLayout {
							spacing: 6px;
							Text {
								text: "Server address (host:port)";
								color: root.classic ? #333333 : #a0a6b2;
								font-size: 12px;
							}
							addr-inp := ThemedInput {
								classic: root.classic;
								text <=> root.server-input-address;
								placeholder: "127.0.0.1:7777";
								accepted => { root.submit-server-modal(); }
								init => { self.focus-input(); }
							}
						}

						VerticalLayout {
							spacing: 6px;
							Text {
								text: "Server password (optional)";
								color: root.classic ? #333333 : #a0a6b2;
								font-size: 12px;
							}
							HorizontalLayout {
								spacing: 8px;
								ThemedInput {
									horizontal-stretch: 1;
									classic: root.classic;
									text <=> root.server-input-password;
									placeholder: "Leave blank if public";
									is-password: !root.server-show-password;
									accepted => { root.submit-server-modal(); }
								}
								ThemedButton {
									classic: root.classic;
									label: root.server-show-password ? "Hide" : "Show";
									clicked => { root.server-show-password = !root.server-show-password; }
								}
							}
						}

						if root.modal-error != "" : Text {
							text: root.modal-error;
							color: root.classic ? #b81d13 : #f07575;
							font-size: 12px;
							wrap: word-wrap;
						}

						HorizontalLayout {
							alignment: end;
							spacing: 8px;
							padding-top: 4px;

							ThemedButton {
								classic: root.classic;
								label: "Cancel";
								clicked => { root.close-modal(); }
							}
							ThemedButton {
								classic: root.classic;
								primary: true;
								label: root.modal-kind == 1 ? "Add Server" : "Save";
								clicked => { root.submit-server-modal(); }
							}
						}
					}
				}

				// 3: Server Password Prompt Dialog
				if root.modal-kind == 3 : Rectangle {
					width: 400px;
					height: dialog-pw-lay.preferred-height;
					x: (parent.width - self.width) / 2;
					y: (parent.height - self.height) / 2;
					background: root.classic ? #f5f5f5 : #1b1d22;
					border-radius: root.classic ? 3px : 8px;
					border-width: 1px;
					border-color: root.classic ? #888888 : #343844;

					TouchArea {}

					dialog-pw-lay := VerticalLayout {
						padding: 20px;
						spacing: 12px;

						Text {
							text: "Server Password Required";
							color: root.classic ? #111111 : #eceef2;
							font-size: 15px;
							font-weight: 600;
						}

						VerticalLayout {
							spacing: 2px;
							Text {
								text: root.prompt-server-title;
								color: root.classic ? #111111 : #eceef2;
								font-size: 13px;
								font-weight: 500;
								overflow: elide;
							}
							Text {
								text: root.prompt-server-address;
								color: root.classic ? #555555 : #858c99;
								font-size: 12px;
							}
						}

						VerticalLayout {
							spacing: 6px;
							Text {
								text: "Password";
								color: root.classic ? #333333 : #a0a6b2;
								font-size: 12px;
							}
							ThemedInput {
								classic: root.classic;
								text <=> root.prompt-password;
								placeholder: "Enter server password";
								is-password: true;
								accepted => { root.submit-password-prompt(); }
								init => { self.focus-input(); }
							}
						}

						CheckOption {
							classic: root.classic;
							checked <=> root.prompt-save-password;
							label: "Remember password for this server";
						}

						if root.modal-error != "" : Text {
							text: root.modal-error;
							color: root.classic ? #b81d13 : #f07575;
							font-size: 12px;
							wrap: word-wrap;
						}

						HorizontalLayout {
							alignment: end;
							spacing: 8px;
							padding-top: 4px;

							ThemedButton {
								classic: root.classic;
								label: "Cancel";
								clicked => { root.close-modal(); }
							}
							ThemedButton {
								classic: root.classic;
								primary: true;
								icon: "play";
								label: "Connect";
								clicked => { root.submit-password-prompt(); }
							}
						}
					}
				}

				// 4: Settings Dialog
				if root.modal-kind == 4 : Rectangle {
					width: 460px;
					height: dialog-cfg-lay.preferred-height;
					x: (parent.width - self.width) / 2;
					y: (parent.height - self.height) / 2;
					background: root.classic ? #f5f5f5 : #1b1d22;
					border-radius: root.classic ? 3px : 8px;
					border-width: 1px;
					border-color: root.classic ? #888888 : #343844;

					TouchArea {}

					dialog-cfg-lay := VerticalLayout {
						padding: 20px;
						spacing: 16px;

						Text {
							text: "Settings";
							color: root.classic ? #111111 : #eceef2;
							font-size: 15px;
							font-weight: 600;
						}

						// Game Folder Path
						VerticalLayout {
							spacing: 6px;
							Text {
								text: "GTA: San Andreas – The Definitive Edition folder";
								color: root.classic ? #222222 : #a0a6b2;
								font-size: 12px;
							}
							HorizontalLayout {
								spacing: 8px;
								ThemedInput {
									horizontal-stretch: 1;
									classic: root.classic;
									text <=> root.settings-game-path;
									placeholder: "C:\\Program Files\\Rockstar Games\\GTA San Andreas - The Definitive Edition";
									edited(v) => { root.settings-game-edited(v); }
									accepted => { root.close-modal(); }
									init => { self.focus-input(); }
								}
								if root.can-browse-folder : ThemedButton {
									classic: root.classic;
									icon: "folder";
									label: "Browse...";
									clicked => { root.browse-game-folder(); }
								}
							}
							Text {
								text: root.settings-game-hint;
								color: root.settings-game-valid
									? (root.classic ? #1e7a2a : #4cc38a)
									: (root.classic ? #b85c00 : #e5a93b);
								font-size: 11px;
								overflow: elide;
							}
						}

						// Theme Picker
						VerticalLayout {
							spacing: 8px;
							Text {
								text: "Launcher theme";
								color: root.classic ? #222222 : #a0a6b2;
								font-size: 12px;
							}

							HorizontalLayout {
								spacing: 10px;

								// Modern option
								Rectangle {
									horizontal-stretch: 1;
									height: 64px;
									border-radius: root.classic ? 3px : 6px;
									border-width: !root.classic ? 2px : 1px;
									border-color: !root.classic
										? #38a169
										: (mod-opt-ta.has-hover ? #7f9db9 : #c4c4c4);
									background: root.classic ? #ffffff : #222825;

									VerticalLayout {
										padding: 10px;
										spacing: 4px;
										alignment: center;

										Text {
											text: "Modern";
											color: root.classic ? #111111 : #eceef2;
											font-size: 13px;
											font-weight: 600;
										}
										Text {
											text: "Dark native desktop layout";
											color: root.classic ? #555555 : #a0a6b2;
											font-size: 11px;
										}
									}

									mod-opt-ta := TouchArea {
										mouse-cursor: pointer;
										clicked => { root.select-theme(false); }
									}
								}

								// Classic option
								Rectangle {
									horizontal-stretch: 1;
									height: 64px;
									border-radius: root.classic ? 3px : 6px;
									border-width: root.classic ? 2px : 1px;
									border-color: root.classic
										? #195fb0
										: (cls-opt-ta.has-hover ? #4d5463 : #2e323c);
									background: root.classic ? #eaf2fb : #141518;

									VerticalLayout {
										padding: 10px;
										spacing: 4px;
										alignment: center;

										Text {
											text: "Classic";
											color: root.classic ? #111111 : #eceef2;
											font-size: 13px;
											font-weight: 600;
										}
										Text {
											text: "SA-MP 0.3.7 browser replica";
											color: root.classic ? #334e6e : #858c99;
											font-size: 11px;
										}
									}

									cls-opt-ta := TouchArea {
										mouse-cursor: pointer;
										clicked => { root.select-theme(true); }
									}
								}
							}
						}

						HorizontalLayout {
							alignment: end;
							padding-top: 4px;

							ThemedButton {
								classic: root.classic;
								primary: true;
								label: "Done";
								clicked => { root.close-modal(); }
							}
						}
					}
				}
			}
		}
	}
}
