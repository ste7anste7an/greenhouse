create table public.greenhouse_history (
  gateway_id text not null,
  record_id text not null,
  observed_at timestamptz not null,
  temperature_c numeric(5, 2),
  humidity_pct smallint,
  ble_battery_pct smallint,
  ble_rssi_dbm smallint,
  wifi_rssi_dbm smallint,
  heater_1_on boolean,
  heater_2_on boolean,
  heater_action smallint,
  heater_source smallint,
  lora_rssi_dbm smallint,
  primary key (gateway_id, record_id)
);

create index greenhouse_history_time
  on public.greenhouse_history (gateway_id, observed_at);

alter table public.greenhouse_history enable row level security;
revoke all on table public.greenhouse_history from anon, authenticated, service_role;
grant select, insert on table public.greenhouse_history to service_role;
