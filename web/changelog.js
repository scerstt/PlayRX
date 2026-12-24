// What changed in each version that went to GitHub, newest first: the What's new page, and the note shown once after an
// update. Versions built in between are not listed: their changes are in the next one that goes to GitHub.
import {t} from './i18n.js';
//
// The top entry is the version being worked on, with EVERYTHING since the last one on GitHub. While working: keep its v
// the same as VERSION, add each change to it, and rewrite or remove a line that a later change replaced, so it reads as
// one release. Before a commit: check it against the changes themselves (git log / git diff since the last version on
// GitHub), and add its version to SHIPPED in that same commit. The next change after it starts a new top entry.
// scripts/check-changelog.js (run by stage-win.sh and export-rx.js) refuses a list that does not keep to this.
//
// One change per line, in words a pilot understands:
//   ['new' | 'better' | 'fixed', 'text']                    both apps
//   ['new', 'text', 'rx']                                   Play RX only

// Someone else's code (or find) in a change: thank them in that change's own line, with a link to their GitHub profile,
// written [name](https://github.com/name). Only such links work here.

// The versions on GitHub, oldest first. The two apps do not always go out together: an entry only one of them has is
// shown as part of the other's next version.
export const SHIPPED = {
  rx: ['0.9.2.44', '0.9.2.55', '0.9.2.62', '0.9.2.80', '0.9.2.108', '0.9.3.01', '0.9.3.03', '0.9.3.43', '0.9.3.44', '0.9.3.45', '0.9.3.46', '0.9.3.47', '0.9.3.64', '0.9.3.65', '0.9.3.66', '0.9.3.74', '0.9.3.82'],
};

export const LOG = [
  {v: '0.9.3.82', d: '2026-12-23', c: [
    ['new', t("changelog.log.c.fpvdroid_a_new_choice_beside_diversity_and_fusion")],
    ['new', t("changelog.log.c.four_switches_for_it_in_settings_picture_weak")],
    ['better', t("changelog.log.c.hdzero_far_fewer_wrong_squares_while_the_quad")],
    ['better', t("changelog.log.c.when_the_usb_port_resets_under_an_adapter")],
    ['new', t("changelog.log.c.tp_link_archer_t5u_plus_adapters_are_recognised")],
    ['better', t("changelog.log.c.windows_adapters_start_about_five_times_faster")],
    ['better', t("changelog.log.c.a_short_usb_hiccup_no_longer_restarts_the_feed")],
    ['better', t("changelog.log.c.an_adapter_that_drops_out_or_is_unplugged")],
    ['fixed', t("changelog.log.c.an_adapter_could_be_opened_in_the_middle_of")],
    ['new', t("changelog.log.c.an_adapter_that_stops_hearing_anything_while")],
    ['new', t("changelog.log.c.signal_analyser_a_new_page_in_the_side_menu")],
    ['new', t("changelog.log.c.the_analyser_says_what_to_change_which_video")],
    ['better', t("changelog.log.c.set_up_adapters_and_the_installer_now_lists")],
    ['new', t("changelog.log.c.adapters_scan_has_a_new_adapter_not_working")],
    ['new', t("changelog.log.c.picture_drop_down_on_the_live_page_auto_4_3")],
    ['fixed', t("changelog.log.c.picture_set_to_auto_no_longer_jumps_between")],
    ['better', t("changelog.log.c.fixing_a_wrong_driver_is_safer_on_laptops")],
  ]},
  {v: '0.9.3.74', d: '2026-12-22', c: [
    ['new', t("changelog.log.c.fusion_a_second_way_to_use_an_adapter")],
    ['better', t("changelog.log.c.analog_the_picture_holds_still_in_a_weak")],
    ['better', t("changelog.log.c.analog_when_the_pc_falls_behind_and_loses")],
    ['new', t("changelog.log.c.record_signal_on_analog_feeds_too_saves_3")],
    ['better', t("changelog.log.c.analog_some_cameras_let_the_whole_picture_s")],
    ['better', t("changelog.log.c.the_note_after_an_update_is_a_larger")],
  ]},
  {v: '0.9.3.66', d: '2026-12-22', c: [
    ['new', t("changelog.log.c.tp_link_archer_t3u_plus_and_t3u_adapters")],
    ['fixed', t("changelog.log.c.with_no_feeds_yet_the_obs_page_points"), 'rx'],
  ]},
  {v: '0.9.3.65', d: '2026-12-22', c: [
    ['fixed', t("changelog.log.c.an_adapter_no_longer_stops_after_about_7"), 'rx'],
  ]},
  {v: '0.9.3.64', d: '2026-12-22', c: [
    ['new', t("changelog.log.c.guided_setup_on_a_new_installation_short_steps")],
    ['new', t("changelog.log.c.recording_the_record_button_on_the_live_page"), 'rx'],
    ['new', t("changelog.log.c.recording_and_a_lost_feed_it_waits_for")],
    ['new', t("changelog.log.c.settings_recording_record_no_signal_static")],
    ['new', t("changelog.log.c.settings_picture_static_instead_of_no_signal_an")],
    ['new', t("changelog.log.c.settings_picture_sharper_feeds_less_compre")],
    ['new', t("changelog.log.c.settings_picture_hdzero_clean_up_stray_wro")],
    ['new', t("changelog.log.c.hdzero_1080p30_and_16_9_hdzero_cameras_are")],
    ['new', t("changelog.log.c.a_warning_on_every_page_when_windows_update")],
    ['new', t("changelog.log.c.what_s_new_each_release_and_what_changed")],
    ['better', t("changelog.log.c.hdzero_a_new_decoder_that_corrects_for_the")],
    ['better', t("changelog.log.c.analog_an_adapter_s_two_antennas_are_lined")],
    ['better', t("changelog.log.c.16_9_cameras_keep_every_line_of_the")],
    ['better', t("changelog.log.c.adapters_scan_has_a_step_by_step_guide")],
    ['better', t("changelog.log.c.labels_on_the_live_feeds_are_easier_to")],
    ['fixed', t("changelog.log.c.a_feed_set_to_hdzero_could_go_back")],
  ]},
  {v: '0.9.3.47', d: '2026-12-06', c: [
    ['fixed', t("changelog.log.c.hdzero_720p60_no_longer_flashes_frames_of_noise")],
  ]},
  {v: '0.9.3.46', d: '2026-12-06', c: [
    ['new', t("changelog.log.c.hdzero_540p60_narrow_band_the_app_finds_the")],
  ]},
  {v: '0.9.3.45', d: '2026-12-06', c: [
    ['new', t("changelog.log.c.hdzero_at_90_fps_for_example_the_nano")],
  ]},
  {v: '0.9.3.44', d: '2026-12-05', c: [
    ['new', t("changelog.log.c.record_signal_on_hdzero_feeds_saves_a_second")],
  ]},
  {v: '0.9.3.43', d: '2026-12-04', c: [
    ['new', t("changelog.log.c.obs_on_off_in_the_top_bar_blanks")],
    ['new', t("changelog.log.c.the_log_page_shows_where_the_processor_time")],
    ['new', t("changelog.log.c.hdzero_set_a_feed_s_system_to_hdzero")],
    ['new', t("changelog.log.c.16_9_analog_cameras_picture_on_each_feed")],
    ['new', t("changelog.log.c.a_16_9_camera_fills_the_whole_frame")],
    ['better', t("changelog.log.c.each_feed_is_its_own_card_so_nothing"), 'rx'],
    ['better', t("changelog.log.c.settings_every_control_sits_in_one_column_and")],
    ['better', t("changelog.log.c.the_obs_page_and_the_feeds_cards_are"), 'rx'],
    ['better', t("changelog.log.c.less_work_for_the_pc_faster_picture_compression")],
    ['better', t("changelog.log.c.a_16_9_camera_gets_a_16_9")],
    ['better', t("changelog.log.c.the_pilot_name_on_a_live_tile_no")],
  ]},
  {v: '0.9.3.06', d: '2026-11-29', c: [
  ]},
  {v: '0.9.3.03', d: '2026-11-29', c: [
    ['better', t("changelog.log.c.the_guide_has_advice_for_slower_pcs_such")],
  ]},
  {v: '0.9.3.01', d: '2026-11-29', c: [
    ['new', t("changelog.log.c.linux_the_app_has_its_own_window_on")],
    ['new', t("changelog.log.c.settings_receivers_spread_decoding_over_mo")],
    ['better', t("changelog.log.c.decoding_is_about_14_faster_for_everyone_with")],
    ['fixed', t("changelog.log.c.a_clean_picture_again_since_0_9_2")],
  ]},
  {v: '0.9.2.108', d: '2026-11-26', c: [
    ['new', t("changelog.log.c.hd_button_on_the_live_page_still_parts")],
    ['new', t("changelog.log.c.settings_picture_sharp_osd_crisper_on_scre")],
    ['new', t("changelog.log.c.usb_3_recovery_settings_receivers_an_adapt")],
    ['new', t("changelog.log.c.usb_check_settings_receivers_20_seconds_of_every")],
  ]},
  {v: '0.9.2.80', d: '2026-11-23', c: [
    ['new', t("changelog.log.c.play_rx_for_macos_apple_silicon_and_linux"), 'rx'],
    ['better', t("changelog.log.c.the_last_leftover_recording_settings_are_g"), 'rx'],
  ]},
  {v: '0.9.2.79', d: '2026-11-23', c: [
  ]},
  {v: '0.9.2.78', d: '2026-11-23', c: [
    ['new', t("changelog.log.c.low_latency_mode_windows_one_feed_in_its")],
    ['better', t("changelog.log.c.obs_sources_reload_themselves_after_an_update")],
    ['fixed', t("changelog.log.c.a_power_cut_while_saving_can_no_longer")],
    ['fixed', t("changelog.log.c.security_other_devices_on_your_network_can_only")],
  ]},
  {v: '0.9.2.62', d: '2026-11-19', c: [
    ['new', t("changelog.log.c.live_page_change_a_feed_s_channel_on")],
    ['better', t("changelog.log.c.full_screen_the_feeds_are_centred_with_a")],
    ['better', t("changelog.log.c.weak_signal_instead_of_no_signal_when_a")],
    ['fixed', t("changelog.log.c.mac_adapters_that_start_in_usb_2_are")],
    ['fixed', t("changelog.log.c.mac_remove_and_everything_else_that_asks_are")],
    ['fixed', t("changelog.log.c.full_screen_with_more_than_one_feed_showed")],
    ['fixed', t("changelog.log.c.an_adapter_that_comes_back_at_usb_2")],
  ]},
  {v: '0.9.2.55', d: '2026-11-18', c: [
    ['better', t("changelog.log.c.feed_node_the_gain_set_on_the_main")],
    ['better', t("changelog.log.c.windows_an_adapter_starts_in_about_11_seconds")],
    ['better', t("changelog.log.c.a_late_block_of_data_from_an_adapter")],
    ['fixed', t("changelog.log.c.feed_nodes_show_up_in_the_list_of")],
    ['fixed', t("changelog.log.c.the_installer_lets_phones_and_feed_nodes_through")],
  ]},
  {v: '0.9.2.44', d: '2026-11-18', c: [
    ['new', t("changelog.log.c.the_first_public_release_of_play_rx"), 'rx'],
    ['new', t("changelog.log.c.a_link_to_the_discord_in_the_side")],
  ]},
  {v: '0.9.2.42', d: '2026-11-18', c: [
    ['new', t("changelog.log.c.the_version_number_shows_in_the_window_title")],
    ['new', t("changelog.log.c.use_a_usb_video_receiver_or_capture_card")],
    ['new', t("changelog.log.c.feed_node_use_the_adapters_of_another_pc")],
    ['better', t("changelog.log.c.a_new_icon_for_live"), 'rx'],
    ['fixed', t("changelog.log.c.removing_a_feed_shows_straight_away"), 'rx'],
    ['fixed', t("changelog.log.c.mac_the_app_builds_again_with_the_fpv")],
  ]},
  {v: '0.9.2', d: '2026-11-16', c: [
    ['new', t("changelog.log.c.fpv_trackside_every_feed_as_its_own_video")],
    ['new', t("changelog.log.c.each_feed_as_a_camera_in_windows_for")],
  ]},
  {v: '0.9.1', d: '2026-11-16', c: [
    ['new', t("changelog.log.c.analog_5_8_ghz_video_from_rtl8812bu_usb")],
  ]},
];

const parts = v => String(v || '').split('.').map(Number);
// < 0, 0, > 0: is version a older than, the same as or newer than b
export const cmpVer = (a, b) => {
  const x = parts(a), y = parts(b);
  for (let i = 0; i < Math.max(x.length, y.length); i++) {
    const d = (x[i] || 0) - (y[i] || 0);
    if (d) return d;
  }
  return 0;
};

// What this app's What's new shows ('league' or 'rx'), newest first: its versions on GitHub and the one being worked on,
// each with every change since the one before, new things first. The first version of all has only what was new.
const KINDS = ['new', 'better', 'fixed'];
export const logFor = app => {
  const mine = [...SHIPPED[app]];
  if (cmpVer(LOG[0].v, mine[mine.length - 1]) > 0) mine.push(LOG[0].v);
  return mine.map((v, i) => {
    const part = LOG.filter(e => cmpVer(e.v, v) <= 0 && (!i || cmpVer(e.v, mine[i - 1]) > 0)).reverse();
    const c = part.flatMap(e => e.c).filter(x => (!x[2] || x[2] === app) && (i || x[0] === 'new'));
    return {v, d: part.length ? part[part.length - 1].d : '', c: KINDS.flatMap(k => c.filter(x => x[0] === k))};
  }).filter(e => e.c.length).reverse();
};
