"""Generate the Grafana dashboards for greenhouse_history."""

import json
from pathlib import Path

DATASOURCE = {"type": "postgres", "uid": "greenhouse-supabase"}
HISTORY = "public.greenhouse_history"
PERIOD = "$__timeFilter(observed_at) AND gateway_id = 'house-t190'"
READINGS = PERIOD + " AND heater_action IS NULL"
DAY = "date_trunc('day', observed_at, 'Europe/Amsterdam')"


def panel(panel_id, title, kind, position, sql, *, unit="short", description="", options=None, table=False):
    x, y, width, height = position
    return {
        "id": panel_id, "title": title, "description": description, "type": kind, "datasource": DATASOURCE,
        "gridPos": {"x": x, "y": y, "w": width, "h": height},
        "targets": [{"refId": "A", "datasource": DATASOURCE, "editorMode": "code", "rawQuery": True,
                     "format": "table" if table else "time_series", "rawSql": sql}],
        "fieldConfig": {"defaults": {"unit": unit, "noValue": "—"}, "overrides": []},
        "options": options or {},
    }


def dashboard(uid, title, panels, days, linked_uid, linked_title):
    return {
        "uid": uid, "title": title, "tags": ["greenhouse"], "timezone": "Europe/Amsterdam",
        "schemaVersion": 41, "time": {"from": f"now-{days}d", "to": "now"}, "refresh": "5m",
        "panels": panels, "links": [{"title": linked_title, "type": "link", "url": f"/analytics/d/{linked_uid}"}],
    }


def readings_graph(fields):
    return (f'SELECT $__timeGroupAlias(observed_at, $__interval), {fields} FROM {HISTORY} '
            f'WHERE {READINGS} GROUP BY 1 ORDER BY 1')


def daily(fields):
    return f'SELECT {DAY} AS "time", {fields} FROM {HISTORY} WHERE {READINGS} GROUP BY 1 ORDER BY 1'


def main():
    overview = dashboard("greenhouse-overview", "Greenhouse overview", [
        panel(1, "Latest temperature", "stat", (0, 0, 8, 4),
              f'SELECT temperature_c FROM {HISTORY} WHERE gateway_id = \'house-t190\' '
              'AND heater_action IS NULL ORDER BY observed_at DESC LIMIT 1', unit="celsius", table=True),
        panel(2, "Latest humidity", "stat", (8, 0, 8, 4),
              f'SELECT humidity_pct FROM {HISTORY} WHERE gateway_id = \'house-t190\' '
              'AND heater_action IS NULL ORDER BY observed_at DESC LIMIT 1', unit="percent", table=True),
        panel(3, "Latest saved reading", "stat", (16, 0, 8, 4),
              f"SELECT extract(epoch FROM max(observed_at)) * 1000 FROM {HISTORY} "
              "WHERE gateway_id = 'house-t190' AND heater_action IS NULL", unit="dateTimeFromNow", table=True),
        panel(4, "Temperature", "timeseries", (0, 4, 12, 9),
              readings_graph('avg(temperature_c) AS "Temperature"'), unit="celsius"),
        panel(5, "Relative humidity", "timeseries", (12, 4, 12, 9),
              readings_graph('avg(humidity_pct) AS "Humidity"'), unit="percent"),
        panel(6, "Heater states", "state-timeline", (0, 13, 24, 6),
              'SELECT observed_at AS "time", CASE heater_1_on WHEN true THEN \'ON\' WHEN false THEN \'OFF\' END '
              'AS "Heater 1", CASE heater_2_on WHEN true THEN \'ON\' WHEN false THEN \'OFF\' END AS "Heater 2" '
              f'FROM {HISTORY} WHERE {READINGS} ORDER BY 1', table=True,
              description="Commanded states reported by the relay. Gaps indicate an unknown state.",
              options={"mergeValues": True, "rowHeight": 0.8}),
    ], 1, "greenhouse-analysis", "Daily statistics and heater events")
    overview["panels"][-1]["fieldConfig"]["defaults"]["mappings"] = [{
        "type": "value", "options": {"ON": {"text": "ON", "color": "green"},
                                    "OFF": {"text": "OFF", "color": "dark-gray"}},
    }]
    analysis = dashboard("greenhouse-analysis", "Greenhouse statistics", [
        panel(1, "Daily temperature", "timeseries", (0, 0, 12, 9),
              daily('min(temperature_c) AS "Min", avg(temperature_c) AS "Mean", max(temperature_c) AS "Max"'),
              unit="celsius"),
        panel(2, "Daily humidity", "timeseries", (12, 0, 12, 9),
              daily('min(humidity_pct) AS "Min", avg(humidity_pct) AS "Mean", max(humidity_pct) AS "Max"'),
              unit="percent"),
        panel(3, "Radio signals", "timeseries", (0, 9, 24, 8),
              f'SELECT $__timeGroupAlias(observed_at, $__interval), avg(ble_rssi_dbm) AS "BLE", '
              f'avg(wifi_rssi_dbm) AS "House Wi-Fi", avg(lora_rssi_dbm) AS "LoRa" FROM {HISTORY} '
              f'WHERE {PERIOD} GROUP BY 1 ORDER BY 1',
              unit="dBm", description="LoRa signal is available on heater command events."),
        panel(4, "Heater commands", "table", (0, 17, 24, 9),
              'SELECT observed_at AS "Time", CASE heater_action WHEN 1 THEN \'Heater 1 ON\' '
              'WHEN 2 THEN \'Heater 1 OFF\' WHEN 3 THEN \'Heater 2 ON\' WHEN 4 THEN \'Heater 2 OFF\' END AS "Command", '
              'CASE heater_source WHEN 0 THEN \'Temperature trigger\' WHEN 1 THEN \'Greenhouse\' '
              f'WHEN 2 THEN \'House\' END AS "Source", lora_rssi_dbm AS "LoRa (dBm)" FROM {HISTORY} '
              f'WHERE {PERIOD} AND heater_action IS NOT NULL ORDER BY observed_at DESC LIMIT 200', table=True),
    ], 7, "greenhouse-overview", "Overview")
    directory = Path(__file__).resolve().parent / "dashboards"
    directory.mkdir(exist_ok=True)
    for name, value in (("overview", overview), ("statistics", analysis)):
        (directory / f"{name}.json").write_text(json.dumps(value, indent=2, ensure_ascii=False) + "\n")


if __name__ == "__main__":
    main()
