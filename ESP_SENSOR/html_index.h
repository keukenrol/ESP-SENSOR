#pragma once

const char MAIN_page[] PROGMEM = R"=====(
<!DOCTYPE html>
<html>
  <head>
    <meta charset="utf-8">
    <meta name="viewport" content="width=device-width,initial-scale=1">
    <title>ESP_SENSOR</title>
    <style>
      body { font-family: sans-serif; margin: 1em; }
      table { border-collapse: collapse; min-width: 300px; box-shadow: 0 0 20px rgba(0,0,0,.15); }
      th { background: #009879; color: #fff; text-align: left; }
      th, td { padding: 5px 10px; }
      tbody tr { border-bottom: 1px solid #ddd; }
      tbody tr:nth-of-type(even) { background: #f3f3f3; }
      tbody tr:last-of-type { border-bottom: 2px solid #009879; }
    </style>
  </head>
  <body>
    <h1>ESP_SENSOR</h1>
    <p><a href="/config">Settings</a></p>
    <table>
      <thead><tr><th>Description</th><th>Value</th><th>Unit</th></tr></thead>
      <tbody>
        <tr><td>Temperature</td><td id="temp"></td><td>&deg;C</td></tr>
        <tr><td>Relative humidity</td><td id="hum"></td><td>%</td></tr>
        <tr><td>Air pressure</td><td id="pres"></td><td>hPa</td></tr>
      </tbody>
    </table>
    <script>
      function show(id, v, d) {
        document.getElementById(id).textContent = (typeof v === "number") ? v.toFixed(d) : "-";
      }
      function getData() {
        fetch("data")
          .then(r => r.json())
          .then(d => { show("temp", d.temp, 2); show("hum", d.hum, 1); show("pres", d.pres, 2); })
          .catch(() => {});  // device asleep or busy: try again next cycle
      }
      setInterval(getData, 1000);
      getData();
    </script>
  </body>
</html>
)=====";
