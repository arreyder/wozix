//! A2-1135: equal-budget generator comparison over real a2emu65
//! profiles. The Bank-1 edge-biased generator targets the fixture's
//! protected call window; at an identical case budget it must deliver
//! strictly more IRQ-window classes than the uniform generator, and it
//! must not regress distinct guest PCs.

use a2_ephyra_adapter::campaign::guest_comparison;

#[test]
fn edge_generator_beats_uniform_irq_windows() {
    let cmp = guest_comparison("bank1", 12).expect("guest comparison runs");
    assert_eq!(cmp.budget, 12);
    // `runs` counts a2emu65 children: each IRQ case runs the fixture
    // twice (baseline + injected), so it is >= the case budget.
    assert!(cmp.uniform.runs >= 12);
    assert!(cmp.edge.runs >= 12);
    assert!(
        cmp.uniform.irq_runs < cmp.edge.irq_runs,
        "delivered IRQs: uniform {} vs edge {}",
        cmp.uniform.irq_runs,
        cmp.edge.irq_runs
    );
    assert!(
        cmp.uniform.irq_windows.len() < cmp.edge.irq_windows.len(),
        "IRQ-window classes: uniform {:?} vs edge {:?}",
        cmp.uniform.irq_windows,
        cmp.edge.irq_windows
    );
    assert!(
        cmp.edge.pcs_distinct >= cmp.uniform.pcs_distinct,
        "edge must not regress distinct PCs ({} vs {})",
        cmp.edge.pcs_distinct,
        cmp.uniform.pcs_distinct
    );
    // Same comparison twice is identical (deterministic seeds + ordering).
    let again = guest_comparison("bank1", 12).expect("second run");
    assert_eq!(cmp.edge.pcs_distinct, again.edge.pcs_distinct);
    assert_eq!(cmp.edge.irq_windows, again.edge.irq_windows);
}
