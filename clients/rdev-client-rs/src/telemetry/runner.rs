use std::sync::{Arc, Mutex};
use std::time::Duration;

use tokio::sync::mpsc;
use tokio::task::JoinHandle;

use crate::protocol::{Message, MessageType};
use crate::session::OutboundEvent;

use super::collector::TelemetryCollector;
use super::types::HostInspectResult;

const IDLE_INTERVAL_MS: u64 = 15_000;
const MIN_LIVE_INTERVAL_MS: u64 = 1_000;
const MAX_LIVE_INTERVAL_MS: u64 = 60_000;

#[derive(Debug, Clone, Copy)]
struct SubUpdate {
    interval_ms: i32,
    detail: bool,
}

#[derive(Clone)]
pub struct TelemetryRunner {
    collector: Arc<Mutex<TelemetryCollector>>,
    state: Arc<Mutex<RunnerState>>,
}

#[derive(Default)]
struct RunnerState {
    sub_tx: Option<mpsc::Sender<SubUpdate>>,
    task: Option<JoinHandle<()>>,
}

impl Default for TelemetryRunner {
    fn default() -> Self {
        Self::new()
    }
}

impl TelemetryRunner {
    pub fn new() -> Self {
        Self {
            collector: Arc::new(Mutex::new(TelemetryCollector::new())),
            state: Arc::new(Mutex::new(RunnerState::default())),
        }
    }

    pub fn start(&self, out_tx: mpsc::Sender<OutboundEvent>) {
        self.stop();
        let (sub_tx, mut sub_rx) = mpsc::channel::<SubUpdate>(8);
        let collector = self.collector.clone();
        let task = tokio::spawn(async move {
            // Send initial HostProfile right after registration.
            if let Ok(Some(p)) = tokio::task::spawn_blocking({
                let collector = collector.clone();
                move || collector.lock().ok().map(|mut c| c.profile())
            })
            .await
            {
                if let Ok(val) = serde_json::to_value(p) {
                    let _ = out_tx
                        .send(OutboundEvent::Message(Message {
                            ty: Some(MessageType::HostProfile),
                            host_profile: Some(val),
                            ..Default::default()
                        }))
                        .await;
                }
            }

            let mut detail = false;
            let mut interval = tokio::time::interval(Duration::from_millis(IDLE_INTERVAL_MS));
            interval.set_missed_tick_behavior(tokio::time::MissedTickBehavior::Skip);
            // Consume initial immediate tick; send warmup sample after 1.2s.
            interval.tick().await;
            let warmup = tokio::time::sleep(Duration::from_millis(1200));
            tokio::pin!(warmup);
            let mut warmup_done = false;

            loop {
                tokio::select! {
                    _ = &mut warmup, if !warmup_done => {
                        warmup_done = true;
                        send_sample(&collector, &out_tx, detail).await;
                    }
                    maybe_sub = sub_rx.recv() => {
                        let Some(sub) = maybe_sub else { break; };
                        if sub.interval_ms <= 0 {
                            detail = false;
                            interval = tokio::time::interval(Duration::from_millis(IDLE_INTERVAL_MS));
                            interval.set_missed_tick_behavior(tokio::time::MissedTickBehavior::Skip);
                            interval.tick().await;
                        } else {
                            let ms = (sub.interval_ms as u64).clamp(MIN_LIVE_INTERVAL_MS, MAX_LIVE_INTERVAL_MS);
                            detail = sub.detail;
                            interval = tokio::time::interval(Duration::from_millis(ms));
                            interval.set_missed_tick_behavior(tokio::time::MissedTickBehavior::Skip);
                            interval.tick().await;
                            send_sample(&collector, &out_tx, detail).await;
                        }
                    }
                    _ = interval.tick() => {
                        send_sample(&collector, &out_tx, detail).await;
                    }
                }
            }
        });

        if let Ok(mut guard) = self.state.lock() {
            guard.sub_tx = Some(sub_tx);
            guard.task = Some(task);
        }
    }

    pub fn subscribe(&self, interval_ms: i32, detail: bool) {
        let tx = self.state.lock().ok().and_then(|g| g.sub_tx.clone());
        if let Some(tx) = tx {
            let _ = tx.try_send(SubUpdate {
                interval_ms,
                detail,
            });
        }
    }

    pub fn handle_inspect(
        &self,
        request_id: String,
        action: String,
        pid: i32,
        out_tx: mpsc::Sender<OutboundEvent>,
    ) {
        let collector = self.collector.clone();
        tokio::spawn(async move {
            let result = tokio::task::spawn_blocking(move || {
                let mut guard = match collector.lock() {
                    Ok(g) => g,
                    Err(_) => {
                        return HostInspectResult {
                            action,
                            error: "collector lock poisoned".to_string(),
                            ..Default::default()
                        };
                    }
                };
                match action.as_str() {
                    "profile" => HostInspectResult {
                        action,
                        profile: Some(guard.profile()),
                        ..Default::default()
                    },
                    "processes" => {
                        let (processes, icons, total_count, restricted) =
                            guard.collect_processes(300);
                        HostInspectResult {
                            action,
                            processes,
                            icons,
                            total_count,
                            restricted,
                            ..Default::default()
                        }
                    }
                    "process_detail" => match guard.process_detail(pid) {
                        Ok((detail, icons)) => HostInspectResult {
                            action,
                            process_detail: Some(detail),
                            icons,
                            ..Default::default()
                        },
                        Err(err) => HostInspectResult {
                            action,
                            error: err,
                            ..Default::default()
                        },
                    },
                    _ => HostInspectResult {
                        error: format!("unsupported inspect action: {action}"),
                        action,
                        ..Default::default()
                    },
                }
            })
            .await
            .unwrap_or_else(|err| HostInspectResult {
                error: err.to_string(),
                ..Default::default()
            });

            if let Some(ref prof) = result.profile {
                if let Ok(val) = serde_json::to_value(prof) {
                    let _ = out_tx
                        .send(OutboundEvent::Message(Message {
                            ty: Some(MessageType::HostProfile),
                            host_profile: Some(val),
                            ..Default::default()
                        }))
                        .await;
                }
            }
            if let Ok(val) = serde_json::to_value(&result) {
                let _ = out_tx
                    .send(OutboundEvent::Message(Message {
                        ty: Some(MessageType::HostInspectResult),
                        request_id,
                        inspect_result: Some(val),
                        ..Default::default()
                    }))
                    .await;
            }
        });
    }

    pub fn stop(&self) {
        if let Ok(mut guard) = self.state.lock() {
            guard.sub_tx = None;
            if let Some(task) = guard.task.take() {
                task.abort();
            }
        }
    }
}

pub struct TelemetryCleanup(pub TelemetryRunner);

impl Drop for TelemetryCleanup {
    fn drop(&mut self) {
        self.0.stop();
    }
}

async fn send_sample(
    collector: &Arc<Mutex<TelemetryCollector>>,
    out_tx: &mpsc::Sender<OutboundEvent>,
    detail: bool,
) {
    let collector = collector.clone();
    let sample =
        tokio::task::spawn_blocking(move || collector.lock().ok().map(|mut c| c.collect(detail)))
            .await
            .ok()
            .flatten();
    if let Some(m) = sample {
        if let Ok(val) = serde_json::to_value(m) {
            let _ = out_tx
                .send(OutboundEvent::Message(Message {
                    ty: Some(MessageType::HostMetrics),
                    host_metrics: Some(val),
                    ..Default::default()
                }))
                .await;
        }
    }
}
