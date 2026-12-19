//! Shared routine-window probe helper (A2-1605, third recurrence of
//! A2-1538/A2-1587/A2-1603): sibling handlers often share identical
//! gate text, so a whole-file `contains` probe survives a mutant that
//! removes the gate from only one routine. Scope probes to a single
//! routine window — from its header/label to the next routine header
//! or its closing brace — and anchor on controlling condition lines.

/// Slice `src` from `start_marker` up to (excluding) `end_marker`.
/// Returns `None` when either marker is missing or out of order.
pub fn extract_routine_window<'a>(src: &'a str, start_marker: &str, end_marker: &str) -> Option<&'a str> {
    let start = src.find(start_marker)?;
    let end = src[start + start_marker.len()..].find(end_marker).map(|i| start + start_marker.len() + i)?;
    Some(&src[start..end])
}

/// True when `needle` appears inside the `[start_marker, end_marker)` window.
pub fn routine_window_contains(src: &str, start_marker: &str, end_marker: &str, needle: &str) -> bool {
    extract_routine_window(src, start_marker, end_marker)
        .map(|w| w.contains(needle))
        .unwrap_or(false)
}

/// Extract one C function: from `header_marker` to its closing brace
/// at column 0 (`\n}\n`), inclusive. Returns `None` when the header or
/// the closing brace is missing.
pub fn extract_function_body<'a>(src: &'a str, header_marker: &str) -> Option<&'a str> {
    let start = src.find(header_marker)?;
    let close = src[start..].find("\n}\n").map(|i| start + i + 3)?;
    Some(&src[start..close])
}

/// True when `needle` appears inside the named function's body.
pub fn function_body_contains(src: &str, header_marker: &str, needle: &str) -> bool {
    extract_function_body(src, header_marker)
        .map(|b| b.contains(needle))
        .unwrap_or(false)
}

#[cfg(test)]
mod tests {
    use super::*;

    // Two handlers sharing identical gate text (the A2-1603 shape).
    const SRC: &str = r#"
static int on_first(void *ctx)
{
    if (b->loading || b->exec_staging) {
        return err1();
    }
    return 0;
}

static int on_second(void *ctx)
{
    if (b->loading || b->exec_staging) {
        return err2();
    }
    return 1;
}
"#;

    #[test]
    fn window_scopes_to_one_routine() {
        assert!(routine_window_contains(SRC, "static int on_first", "static int on_second", "return err1();"));
        assert!(!routine_window_contains(SRC, "static int on_first", "static int on_second", "return err2();"));
        // function-body extraction stops at the first closing brace
        let body = extract_function_body(SRC, "static int on_first").expect("body");
        assert!(body.contains("return err1();"));
        assert!(!body.contains("return err2();"));
        assert!(body.trim_end().ends_with('}'));
    }

    #[test]
    fn whole_file_probe_would_survive_windowed_mutant() {
        // Removing the gate from on_first only: whole-file contains
        // still finds it (in on_second); the windowed probe does not.
        let mutated = SRC.replacen("if (b->loading || b->exec_staging) {\n        return err1();", "if (0) {\n        return err1();", 1);
        assert!(mutated.contains("if (b->loading || b->exec_staging)"), "sibling copy remains");
        assert!(!routine_window_contains(&mutated, "static int on_first", "static int on_second", "if (b->loading || b->exec_staging)"));
        let second = extract_function_body(&mutated, "static int on_second").expect("second body");
        assert!(second.contains("if (b->loading || b->exec_staging)"), "sibling gate intact");
    }

    #[test]
    fn missing_markers_are_false_not_panic() {
        assert!(extract_routine_window(SRC, "nope", "static int on_second").is_none());
        assert!(extract_routine_window(SRC, "static int on_second", "static int on_first").is_none());
        assert!(extract_function_body(SRC, "static int nope").is_none());
        assert!(!routine_window_contains(SRC, "nope", "also_nope", "x"));
        assert!(!function_body_contains(SRC, "nope", "x"));
    }
}
