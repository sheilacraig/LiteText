#pragma once

#include <QObject>
#include <functional>

namespace litetext {

class MainWindow;

class IntegrationTests : public QObject {
    Q_OBJECT
private:
    static bool saveAndWait(MainWindow& window, const std::function<bool()>& start);
    static bool flushDrafts(MainWindow& window);
    static bool closeWindow(MainWindow& window);

private slots:
    void test_workspace_tabs_and_history();
    void test_workspace_skips_multiple_missing_files();
    void test_workspace_crash_recovery();
    void test_workspace_paged_and_isolation();
    void test_workspace_encoding_and_disable();
    void test_workspace_isolates_unavailable_copies();
    void test_workspace_reopen_split_and_close_edge_cases();
    void test_workspace_handoff_crash_no_duplicate();
    void test_workspace_large_snapshot();
    void test_ai_preview_survives_document_close();
    void test_ai_confirm_rejects_changed_scope();
    void test_ai_settings_clear_keys_and_revoke_grant();
    void test_ai_history_dialog_respects_service_switch();
    void test_slow_draft_timeout_keeps_events_alive_and_destruction_safe();
    void test_large_draft_snapshot_writes_off_ui_thread_and_preserves_bytes();
    void test_close_timeout_keeps_window_open_and_ignores_late_completion();
    void test_close_prompt_tracks_document_during_save();
    void test_close_after_conflict_or_failed_save();
    void test_draft_retyped_while_empty_snapshot_pending();
    void test_draft_directory_switch_failure_keeps_old_owner();
    void test_continuous_draft_input_is_checkpointed();
    void test_discard_failed_draft_removes_old_copy();
    void test_deferred_save_rejects_changed_target();
    void test_pending_save_keeps_blank_tab_identity();
    void test_ignore_external_change_until_next_write();
    void test_close_after_save_rechecks_guards_data();
    void test_close_after_save_rechecks_guards();
    void test_edit_immediately_after_draft_restore_data();
    void test_edit_immediately_after_draft_restore();
    void test_close_waits_for_draft_marks_and_retries();
    void test_detach_preserves_latest_draft_marks();
    void test_save_as_draft_path_waits_asynchronously_for_old_snapshot();
    void test_replace_orchestrator_phases_cancel_and_commit();
    void test_E01_utf8_bom_eol_and_chinese_path();
    void test_paged_save_preserves_leading_text_bom();
    void test_E02_window_blocks_invalid_files();
    void test_E03_tabs_readonly_and_external_change();
    void test_E04_selection_replace_all_and_single_undo();
    void test_A01_default_off_and_minimal_selection_scope();
    void test_A02_staleness_guard_on_edit_switch_close();
    void test_A04_accept_undo_and_open_new_tab();
    void test_A05_ime_tab_esc_and_inline_ghost_cancellation();
    void test_A07_per_field_authorization_and_preview_match();
    void test_A08_snapshot_invalidation_and_no_cloud_fallback();
    void test_D01_untitled_draft_autosave_no_close_prompt_and_restore();
    void test_E06_preferences_default_save_dir_and_open_preserves_indent();
    void test_draft_flush_failure_blocks_silent_exit();
    void test_ai_endpoint_switch_disables_retry_button();
    void test_theme_switching_and_command_registry_sync();
    void test_unicode_kelvin_selection_replace_all_and_replace_one();
    void test_selection_only_replace_one_never_escapes_locked_scope();
    void test_ai_stale_and_truncated_proposal_disables_insert_at_caret();
    void test_find_replace_bar_replace_edit_does_not_rescan_large_doc();
    void test_P0_01_cross_service_ai_isolation_full_matrix();
    void test_http200_sse_error_disables_replace_and_protects_text();
    void test_draft_save_as_own_draft_path_preserves_target_file();
    void test_draft_two_windows_isolation_and_manifest_failure_sync_state();
    void test_draft_directory_cleanup_retries_independently();
    void test_find_replace_bar_reopen_replace_captures_new_selection();
    void test_redirect_never_forwards_selection_or_credentials();
    void test_ai_response_integrity_and_json_fallback();
    void test_draft_toggle_keeps_exclusive_owner_and_save_as_releases();
    void test_draft_save_as_own_path_survives_manifest_retry();
    void test_draft_restore_requires_manifest_commit_and_retries_locked_files();
    void test_find_range_and_counts_follow_document_edits();
    void test_background_open_cancel_deduplicate_and_keep_new_input();
    void test_bulk_replace_cancellation_and_stale_snapshot();
    void test_bulk_cancel_before_writing_keeps_previous_redo();
    void test_bulk_cancellation_in_slices_preserves_earlier_edits();
    void test_bulk_rollback_cannot_redo_partial_edit();
    void test_bulk_replace_unicode_scope_undo_redo_and_delete();
    void test_replace_all_collapses_multicursor_and_defaults_to_case_sensitive();
};

} // namespace litetext
