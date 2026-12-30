"use strict";

try {
	if (location.pathname.endsWith("/") && localStorage.getItem("heroes-language") === "ru")
		location.replace("ru.html");
} catch {
	// Language links also work when storage is disabled.
}

for (const link of document.querySelectorAll(".language a")) {
	link.addEventListener("click", () => {
		try {
			localStorage.setItem("heroes-language", link.lang);
		} catch {
			// Private browsing can disable storage.
		}
	});
}

const viewer = document.querySelector(".viewer");
const slider = viewer.querySelector("input");
const views = viewer.querySelectorAll("button");
const percent = new Intl.NumberFormat(document.documentElement.lang, { style: "percent" });

function compare() {
	const split = slider.valueAsNumber;
	viewer.style.setProperty("--split", split + "%");
	slider.setAttribute("aria-valuetext", "Classic 2D " + percent.format(split / 100) + ", Heroes3D " + percent.format((100 - split) / 100));
	for (const button of views) {
		const active = button.value === "50" ? split > 0 && split < 100 : split === Number(button.value);
		button.setAttribute("aria-pressed", String(active));
	}
}

slider.addEventListener("input", compare);
for (const button of views) {
	button.addEventListener("click", () => {
		slider.value = button.value;
		compare();
	});
}
compare();
viewer.classList.add("interactive");
