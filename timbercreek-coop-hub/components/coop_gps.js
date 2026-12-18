(function () {
  "use strict";

  const entityNames = ["Coop Latitude", "Coop Longitude"];
  const buttonAttribute = "data-coop-gps-button";
  let observer = null;

  function findEntityRow(name) {
    const candidates = Array.from(document.querySelectorAll("body *"));
    const label = candidates.find(function (element) {
      if (element.children.length !== 0) return false;
      return (element.textContent || "").trim() === name;
    });

    if (!label) return null;
    return label.closest("tr, li, section, article, .row, .entity") ||
      label.parentElement;
  }

  function findNumberInput(row) {
    if (!row) return null;
    return row.querySelector(
      "input[type='number'], input[type='range'], input:not([type]), input"
    );
  }

  function setInputValue(input, value) {
    if (!input) return false;
    input.value = value;
    input.dispatchEvent(new Event("input", { bubbles: true }));
    input.dispatchEvent(new Event("change", { bubbles: true }));
    return true;
  }

  function fillCoordinates(position) {
    const latitude = position.coords.latitude.toFixed(6);
    const longitude = position.coords.longitude.toFixed(6);
    const latitudeRow = findEntityRow("Coop Latitude");
    const longitudeRow = findEntityRow("Coop Longitude");
    const latitudeInput = findNumberInput(latitudeRow);
    const longitudeInput = findNumberInput(longitudeRow);

    if (!setInputValue(latitudeInput, latitude) ||
        !setInputValue(longitudeInput, longitude)) {
      window.alert("Could not find the latitude and longitude controls.");
      return;
    }

    window.dispatchEvent(new Event("resize"));
  }

  function requestGps(button) {
    if (!navigator.geolocation) {
      window.alert("Browser GPS is unavailable.");
      return;
    }

    button.disabled = true;
    button.textContent = "Locating...";
    navigator.geolocation.getCurrentPosition(
      function (position) {
        fillCoordinates(position);
        button.disabled = false;
        button.textContent = "Use GPS";
      },
      function (error) {
        const message = error && error.message
          ? error.message
          : "Location permission was denied.";
        window.alert("Unable to get browser GPS: " + message);
        button.disabled = false;
        button.textContent = "Use GPS";
      },
      {
        enableHighAccuracy: true,
        timeout: 15000,
        maximumAge: 60000
      }
    );
  }

  function injectButtons() {
    entityNames.forEach(function (name) {
      const row = findEntityRow(name);
      if (!row || row.querySelector("[" + buttonAttribute + "]")) return;

      const button = document.createElement("button");
      button.type = "button";
      button.textContent = "Use GPS";
      button.setAttribute(buttonAttribute, "true");
      button.style.margin = "0 0 0 8px";
      button.style.cursor = "pointer";
      button.addEventListener("click", function () {
        requestGps(button);
      });
      row.appendChild(button);
    });
  }

  if (document.readyState === "loading") {
    document.addEventListener("DOMContentLoaded", injectButtons);
  } else {
    injectButtons();
  }

  observer = new MutationObserver(injectButtons);
  observer.observe(document.documentElement, {
    childList: true,
    subtree: true
  });
})();
