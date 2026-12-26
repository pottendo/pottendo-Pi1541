/*
 * web-search.js
 *
 * This file is part of pottendo-Pi1541
 * See README for copyright notice.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA
 * 02111-1307  USA.
 * 
 * This code has been vibe-coded using MAI Code 2, prompted by pottendo
 * baed on @skyie's work
 */
"use strict";

(function () {
	const proxy = "/web/pi1541-proxy.html?";
	const supportedExtensions = /\.(d64|g64|d71|d81|imd|nib|nbz|t64|png|lst|txt|nfo|zip|prg)$/i;
	const mountableExtensions = /\.(d64|g64|d71|d81|t64|prg)$/i;
	const previewExtensions = /\.(d64|g64|d71|d81|imd|nib|nbz|t64|prg)$/i;
	const downloadCache = new Map();
	const pageSize = 25;
	let searchResults = [];
	let currentPage = 1;

	const elements = {
		externalText: document.getElementById("externalText"),
		form: document.getElementById("search-form"),
		provider: document.getElementById("provider"),
		providerHelp: document.getElementById("provider-help"),
		query: document.getElementById("query"),
		searchButton: document.getElementById("search-button"),
		status: document.getElementById("status"),
		resultsTable: document.getElementById("results-table"),
		results: document.getElementById("results"),
		pagination: document.getElementById("pagination"),
		firstPage: document.getElementById("first-page"),
		previousPage: document.getElementById("previous-page"),
		nextPage: document.getElementById("next-page"),
		lastPage: document.getElementById("last-page"),
		pagePosition: document.getElementById("page-position"),
		previewDialog: document.getElementById("preview-dialog"),
		previewClose: document.getElementById("preview-close"),
		previewTitle: document.getElementById("preview-title"),
		previewLoading: document.getElementById("preview-loading"),
		previewContent: document.getElementById("preview-content"),
		previewDetails: document.getElementById("preview-details"),
		previewArchiveStatus: document.getElementById("preview-archive-status"),
		previewArchive: document.getElementById("preview-archive"),
		previewDirectory: document.getElementById("preview-directory"),
		previewDownloads: document.getElementById("preview-downloads"),
		previewStatus: document.getElementById("preview-status"),
		automount: document.getElementById("automount")
	};

	window.confirmReset = event => {
		if (confirm("Are you sure?")) return true;
		event.preventDefault();
		return false;
	};

	const providers = {
		csdb: {
			name: "CSDb",
			help: "Search the Commodore 64 Scene Database for releases and show its download links.",
			searchUrl: query => "https://csdb.dk/search/?seinsel=releases&search=" + encodeURIComponent(query) + "&all=1",
			search: async query => parseCsdbResults(await fetchText(providers.csdb.searchUrl(query))),
			details: async result => parseCsdbRelease(await fetchText(result.url), result)
		}
	};

	function setStatus(message, kind) {
		elements.status.className = kind ? "alert status alert-" + kind : "status";
		elements.status.textContent = message || "";
	}

	function proxyUrl(url) {
		return proxy + url;
	}

	async function fetchResponse(url) {
		const response = await fetch(proxyUrl(url));
		if (!response.ok) {
			const error = new Error(response.status + " " + response.statusText);
			error.status = response.status;
			throw error;
		}
		return response;
	}

	async function fetchText(url) {
		return (await fetchResponse(url)).text();
	}

	function parseDocument(html) {
		return new DOMParser().parseFromString(html, "text/html");
	}

	function absoluteUrl(url, base) {
		try {
			return new URL(url, base).toString();
		} catch (error) {
			return "";
		}
	}

	function decodeFilename(value) {
		try {
			return decodeURIComponent(value);
		} catch (error) {
			return value;
		}
	}

	function parseCsdbResults(html) {
		const doc = parseDocument(html);
		const directRelease = doc.querySelector('meta[property="og:url"][content*="/release/?id="]');
		if (directRelease) {
			const release = parseCsdbRelease(html);
			return release.id ? [{
				id: release.id,
				name: release.name,
				group: release.group,
				type: release.type,
				date: release.date,
				url: release.url,
				downloads: release.downloads
			}] : [];
		}

		const results = [];
		doc.querySelectorAll("ol > li").forEach(li => {
			const link = li.querySelector('a[href*="/release/?id="]');
			if (!link) return;
			const idMatch = link.getAttribute("href").match(/id=(\d+)/);
			if (!idMatch) return;

			const text = li.textContent;
			const typeMatch = text.match(/\(([^)]*(?:Demo|Intro|Game|Crack|Music|Graphics|Diskmag|Tool|Misc|Release|Collection)[^)]*)\)/i);
			const creators = Array.from(li.querySelectorAll(
				'a[href*="/group/?id="], a[href*="/scener/?id="]'
			)).map(item => item.textContent.trim());
			const dateNode = li.querySelector('font[color="#32E814"]');
			results.push({
				id: Number(idMatch[1]),
				name: link.textContent.trim(),
				group: creators.join(", "),
				type: typeMatch ? typeMatch[1].trim() : "",
				date: dateNode ? dateNode.textContent.replace(/[()]/g, "").trim() : "",
				url: absoluteUrl(link.getAttribute("href"), "https://csdb.dk/")
			});
		});
		return results;
	}

	function parseCsdbRelease(html, fallback) {
		const doc = parseDocument(html);
		const idMatch = html.match(/property="og:url" content="[^"]*release\/\?id=(\d+)"/);
		const titleMatch = html.match(/<title>\[CSDb\]\s*-\s*(.+?)\s+by\s+(.+?)(?:\s*\(\d{4}\))?\s*<\/title>/i);
		const dateMatch = html.match(/Release Date\s*:[\s\S]*?(\d{1,2}\s+\w+\s+\d{4})/);
		const type = doc.querySelector('a[href*="rrelease_type"]');
		const downloads = [];
		const seen = new Set();

		doc.querySelectorAll('a[href*="download.php?id="]').forEach(link => {
			const url = absoluteUrl(link.getAttribute("href"), "https://csdb.dk/release/");
			const label = link.textContent.trim();
			const filename = decodeFilename(label.split("/").pop().split("?")[0] || ("csdb-" + (fallback?.id || idMatch?.[1])));
			if (!url || seen.has(url)) return;
			seen.add(url);
			downloads.push({ url, filename, externalUrl: label });
		});

		const year = titleMatch?.[0].match(/\((\d{4})\)/)?.[1] || dateMatch?.[1].match(/\d{4}/)?.[0] || "";
		const ratingMatch = html.match(/([\d.]+)\/10\s*\((\d+)\s*votes?\)/);
		const party = doc.querySelector('a[href*="/event/?id="]')?.textContent.trim() || "";
		return {
			id: idMatch ? Number(idMatch[1]) : fallback?.id || null,
			name: titleMatch ? decodeEntities(titleMatch[1]) : fallback?.name || "",
			year,
			group: titleMatch ? decodeEntities(titleMatch[2]) : fallback?.group || "",
			type: type ? type.textContent.trim() : fallback?.type || "",
			date: dateMatch ? dateMatch[1] : fallback?.date || "",
			party,
			rating: ratingMatch ? Number(ratingMatch[1]) : null,
			votes: ratingMatch ? Number(ratingMatch[2]) : null,
			url: absoluteUrl(doc.querySelector('meta[property="og:url"]')?.content || "", "https://csdb.dk/")
				|| fallback?.url || "",
			downloads
		};
	}

	function decodeEntities(value) {
		const textarea = document.createElement("textarea");
		textarea.innerHTML = value.trim();
		return textarea.value;
	}

	function button(text, className, action) {
		const element = document.createElement("button");
		element.type = "button";
		element.className = "btn " + className;
		element.textContent = text;
		element.addEventListener("click", action);
		return element;
	}

	const icons = {
		open: '<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" aria-hidden="true"><path d="M14 3h7v7"/><path d="M10 14 21 3"/><path d="M21 14v5a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2V5a2 2 0 0 1 2-2h5"/></svg>',
		download: '<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" aria-hidden="true"><path d="M12 3v12"/><path d="m7 10 5 5 5-5"/><path d="M5 21h14"/></svg>'
	};

	function iconAction(type, title, action) {
		const control = action ? document.createElement("button") : document.createElement("a");
		control.className = "btn btn-success btn-sm result-action-icon";
		control.title = title;
		control.setAttribute("aria-label", title);
		control.innerHTML = icons[type];
		if (action) {
			control.type = "button";
			control.addEventListener("click", action);
		}
		return control;
	}

	function renderResults(results) {
		searchResults = results;
		currentPage = 1;
		renderCurrentPage();
	}

	function renderCurrentPage() {
		const pageCount = Math.ceil(searchResults.length / pageSize);
		const results = searchResults.slice((currentPage - 1) * pageSize, currentPage * pageSize);
		elements.results.replaceChildren();
		elements.resultsTable.hidden = results.length === 0;
		elements.pagination.hidden = pageCount <= 1;
		elements.firstPage.disabled = currentPage === 1;
		elements.previousPage.disabled = currentPage === 1;
		elements.nextPage.disabled = currentPage === pageCount;
		elements.lastPage.disabled = currentPage === pageCount;
		elements.pagePosition.textContent = "Page " + currentPage + " of " + pageCount;

		results.forEach(result => {
			const row = document.createElement("tr");
			const actionCell = document.createElement("td");
			const actionRow = document.createElement("div");
			actionRow.className = "result-action";
			const detailButton = iconAction("download", "Download & install", () => showDownloads(result));
			detailButton.disabled = !result.url && !result.downloads?.length;
			actionRow.append(detailButton);
			if (result.url) {
				const sourceLink = iconAction("open", "Open CSDb");
				sourceLink.href = result.url;
				sourceLink.target = "_blank";
				sourceLink.rel = "noopener";
				actionRow.append(sourceLink);
			}
			actionCell.append(actionRow);

			row.append(actionCell);
			[result.name, result.group, result.type, result.date].forEach(value => {
				const cell = document.createElement("td");
				cell.textContent = value || "";
				row.append(cell);
			});
			elements.results.append(row);
		});
	}

	function setPage(page) {
		const pageCount = Math.max(1, Math.ceil(searchResults.length / pageSize));
		currentPage = Math.min(pageCount, Math.max(1, page));
		renderCurrentPage();
		const first = (currentPage - 1) * pageSize + 1;
		const last = Math.min(currentPage * pageSize, searchResults.length);
		setStatus("Results " + first + "-" + last + " of " + searchResults.length + " from "
			+ providers[elements.provider.value].name + ".");
		elements.resultsTable.scrollIntoView({ behavior: "smooth", block: "start" });
	}

	async function showDownloads(result) {
		const provider = providers[elements.provider.value];
		elements.previewTitle.textContent = "Release details";
		elements.previewLoading.hidden = false;
		elements.previewContent.hidden = true;
		setPreviewStatus("Loading " + (result.name || "release") + "...");
		elements.previewDetails.replaceChildren();
		elements.previewArchive.replaceChildren();
		elements.previewArchiveStatus.textContent = "No archive selected.";
		elements.previewDirectory.textContent = "Select a disk image to preview.";
		setPreviewStyle("");
		elements.previewDownloads.replaceChildren();
		elements.previewDialog.showModal();
		try {
			const details = await provider.details(result);
			const downloads = Array.isArray(details) ? details : details.downloads;
			renderPreview(details, downloads);
			setPreviewStatus(downloads.length + " download" + (downloads.length === 1 ? "" : "s") + " found.");
			previewDownloads(downloads);
		} catch (error) {
			elements.previewLoading.hidden = true;
			setPreviewStatus(error.message + " (" + provider.name + ")", "danger");
		}
	}

	function renderPreview(details, downloads) {
		const release = Array.isArray(details) ? {} : details;
		elements.previewTitle.textContent = release.name || "Release details";
		elements.previewDetails.replaceChildren();
		[
			["Release", release.name + (release.year ? " [" + release.year + "]" : "")],
			["Group", release.group],
			["Date", release.date],
			["Party", release.party],
			["Rating", release.rating != null ? release.rating + "/10" + (release.votes ? " (" + release.votes + " votes)" : "") : ""],
			["Type", release.type],
			["CSDb", release.url],
			["Save path", buildInstallPath(release).subdirPath]
		].forEach(([label, value]) => {
			if (!value) return;
			const row = document.createElement("tr");
			const heading = document.createElement("th");
			heading.textContent = label;
			const cell = document.createElement("td");
			if (label === "CSDb") {
				const link = document.createElement("a");
				link.href = value;
				link.target = "_blank";
				link.rel = "noopener";
				link.textContent = value;
				cell.append(link);
			} else {
				cell.textContent = value;
				if (label === "Save path") cell.className = "preview-path";
			}
			row.append(heading, cell);
			elements.previewDetails.append(row);
		});

		elements.previewDownloads.replaceChildren();
		downloads.forEach(download => {
			const item = document.createElement("div");
			item.className = "list-group-item list-group-item-dark";
			const name = document.createElement("span");
			name.className = "download-name";
			name.textContent = download.filename;
			const actions = document.createElement("span");
			actions.append(
				button("Download", "btn-secondary btn-sm", event => downloadFile(download, event.currentTarget)),
				document.createTextNode(" "),
				button("Save to Pi", "btn-success btn-sm", event => saveToPi(release, download, event.currentTarget))
			);
			item.append(name, actions);
			elements.previewDownloads.append(item);
		});
		elements.previewLoading.hidden = true;
		elements.previewContent.hidden = false;
		if (!downloads.length) setPreviewStatus("No download links were found for this result.", "warning");
	}

	function setPreviewStatus(message, kind) {
		elements.previewStatus.className = kind ? "alert mb-2 alert-" + kind : "mb-2";
		elements.previewStatus.textContent = message || "";
	}

	function busyButton(target, busy, label) {
		target.disabled = busy;
		target.textContent = label;
	}

	async function fetchDownload(download) {
		if (!downloadCache.has(download.url)) {
			const pending = fetchDownloadUncached(download);
			downloadCache.set(download.url, pending);
			pending.catch(() => downloadCache.delete(download.url));
		}
		return downloadCache.get(download.url);
	}

	async function fetchDownloadUncached(download) {
		const response = await fetchResponse(download.url);
		const blob = await response.blob();
		const disposition = response.headers.get("Content-Disposition");
		const match = disposition?.match(/filename\*?=(?:UTF-8''|")?([^";]+)/i);
		let filename = download.filename;
		if (match) {
			filename = decodeFilename(match[1].trim());
		}
		return { blob, filename };
	}

	async function downloadFile(download, target) {
		busyButton(target, true, "Downloading...");
		try {
			const file = await fetchDownload(download);
			const url = URL.createObjectURL(file.blob);
			const link = document.createElement("a");
			link.href = url;
			link.download = file.filename;
			link.click();
			setTimeout(() => URL.revokeObjectURL(url), 1000);
			setPreviewStatus("Download started: " + file.filename);
		} catch (error) {
			setPreviewStatus("Download failed: " + error.message, "danger");
		} finally {
			busyButton(target, false, "Download");
		}
	}

	async function saveToPi(release, download, target) {
		const installPath = buildInstallPath(release);
		busyButton(target, true, "Saving...");
		setPreviewStatus("Downloading " + download.filename + "...");
		try {
			const file = await fetchDownload(download);
			if (!supportedExtensions.test(file.filename)) {
				throw new Error("Pi1541 does not accept ." + (file.filename.split(".").pop() || "unknown") + " files");
			}
			setPreviewStatus(/\.zip$/i.test(file.filename) ? "Extracting " + file.filename + "..." : "Preparing upload...");
			const files = /\.zip$/i.test(file.filename)
				? await extractZip(file.blob)
				: [file];
			if (!files.length) throw new Error("The archive contains no Pi1541-compatible files");
			setPreviewStatus("Creating SD:/1541" + installPath.subdirPath + "...");
			await createInstallDirectories(installPath);
			for (let index = 0; index < files.length; index++) {
				const extractedFile = files[index];
				setPreviewStatus("Saving " + extractedFile.filename + " (" + (index + 1) + "/" + files.length + ")...");
				await uploadToPi(installPath.subdirPath, extractedFile);
			}
			const isArchive = /\.zip$/i.test(file.filename);
			const diskImages = files.map(file => file.filename).filter(filename => mountableExtensions.test(filename));
			if (diskImages.length && (diskImages.length > 1 || isArchive)) {
				setPreviewStatus("Creating _autoswap.lst...");
				await uploadToPi(installPath.subdirPath, {
					filename: "_autoswap.lst",
					blob: new Blob([diskImages.concat("dos1541").join("\n")], { type: "text/plain" })
				});
			}
			const mountFile = isArchive
				? (diskImages.length ? "_autoswap.lst" : null)
				: files.find(saved => previewExtensions.test(saved.filename))?.filename;
			if (elements.automount.checked && mountFile) {
				setPreviewStatus("Mounting " + mountFile + "...");
				await mountFromPi(installPath.subdirPath + "/" + mountFile);
			}
			setPreviewStatus("Saved " + files.length + " file" + (files.length === 1 ? "" : "s")
				+ " to SD:/1541" + installPath.subdirPath
				+ (elements.automount.checked && mountFile ? " and mounted " + mountFile : ""));
		} catch (error) {
			setPreviewStatus("Save failed: " + error.message, "danger");
		} finally {
			busyButton(target, false, "Save to Pi");
		}
	}

	async function previewDownloads(downloads) {
		const directImage = downloads.find(download => previewExtensions.test(download.filename));
		if (directImage) {
			await previewDownloadImage(directImage);
		}
		await previewArchive(downloads);
	}

	async function previewDownloadImage(download) {
		elements.previewArchive.replaceChildren();
		elements.previewArchiveStatus.textContent = download.filename;
		try {
			elements.previewDirectory.textContent = "Loading directory...";
			const file = await fetchDownload(download);
			await previewImage(file);
		} catch (error) {
			elements.previewDirectory.textContent = "Preview failed: " + error.message;
		}
	}

	async function previewArchive(downloads) {
		const archive = downloads.find(download => /\.zip$/i.test(download.filename));
		elements.previewArchive.replaceChildren();
		if (!archive) {
			elements.previewArchiveStatus.textContent = "No ZIP archive in this release.";
			return;
		}
		elements.previewArchiveStatus.textContent = "Reading " + archive.filename + "...";
		try {
			const file = await fetchDownload(archive);
			const entries = await readZipEntries(file.blob);
			elements.previewArchiveStatus.textContent = entries.length
				+ " file" + (entries.length === 1 ? "" : "s") + " in " + file.filename;
			entries.forEach(entry => {
				const previewable = previewExtensions.test(entry.filename);
				const row = document.createElement(previewable ? "button" : "div");
				row.className = "archive-entry";
				if (previewable) row.type = "button";
				const name = document.createElement("span");
				name.textContent = entry.name;
				const size = document.createElement("span");
				size.textContent = formatSize(entry.size);
				row.append(name, size);
				if (previewable) {
					row.title = "Preview " + entry.name;
					row.addEventListener("click", async () => {
						elements.previewArchive.querySelectorAll(".selected").forEach(selected =>
							selected.classList.remove("selected"));
						row.classList.add("selected");
						elements.previewDirectory.textContent = "Loading directory...";
						try {
							const extracted = await extractZipEntry(file.blob, entry);
							await previewImage(extracted);
						} catch (error) {
							elements.previewDirectory.textContent = "Preview failed: " + error.message;
						}
					});
				}
				elements.previewArchive.append(row);
			});
			const firstImage = entries.find(entry => previewExtensions.test(entry.filename));
			if (firstImage) {
				const extracted = await extractZipEntry(file.blob, firstImage);
				await previewImage(extracted);
				const rows = elements.previewArchive.querySelectorAll("button.archive-entry");
				if (rows.length) rows[0].classList.add("selected");
			}
		} catch (error) {
			elements.previewArchiveStatus.textContent = "Could not list archive: " + error.message;
		}
	}

	async function previewImage(file) {
		setPreviewStyle(file.filename);
		const form = new FormData();
		form.append("diskimage", new File([file.blob], file.filename), file.filename);
		const response = await fetch("/web/image-preview.html", { method: "POST", body: form });
		if (!response.ok) {
			throw new Error("Pi1541 cannot preview " + file.filename + " (HTTP " + response.status + ")");
		}
		elements.previewDirectory.innerHTML = await response.text();
	}

	function setPreviewStyle(filename) {
		elements.previewDirectory.classList.remove("preview-c128", "preview-cpm");
		if (/\.d71$/i.test(filename)) {
			elements.previewDirectory.classList.add("preview-c128");
		} else if (/\.imd$/i.test(filename)) {
			elements.previewDirectory.classList.add("preview-cpm");
		}
	}

	async function readZipEntries(blob) {
		const buffer = await blob.arrayBuffer();
		const view = new DataView(buffer);
		let end = -1;
		for (let offset = buffer.byteLength - 22; offset >= Math.max(0, buffer.byteLength - 65557); offset--) {
			if (view.getUint32(offset, true) === 0x06054b50) {
				end = offset;
				break;
			}
		}
		if (end < 0) throw new Error("not a ZIP archive");
		const count = view.getUint16(end + 10, true);
		let offset = view.getUint32(end + 16, true);
		if (count === 0xffff || offset === 0xffffffff) throw new Error("ZIP64 archives are not supported");
		const entries = [];
		const decoder = new TextDecoder("utf-8");
		for (let index = 0; index < count; index++) {
			if (view.getUint32(offset, true) !== 0x02014b50) throw new Error("invalid ZIP directory");
			const method = view.getUint16(offset + 10, true);
			const compressedSize = view.getUint32(offset + 20, true);
			const size = view.getUint32(offset + 24, true);
			const nameLength = view.getUint16(offset + 28, true);
			const extraLength = view.getUint16(offset + 30, true);
			const commentLength = view.getUint16(offset + 32, true);
			const localOffset = view.getUint32(offset + 42, true);
			const name = decoder.decode(new Uint8Array(buffer, offset + 46, nameLength));
			if (!name.endsWith("/")) {
				entries.push({ name, filename: name.split("/").pop(), method, compressedSize, size, localOffset });
			}
			offset += 46 + nameLength + extraLength + commentLength;
		}
		return entries;
	}

	async function extractZip(blob) {
		const entries = await readZipEntries(blob);
		const files = [];
		for (const entry of entries) {
			files.push(await extractZipEntry(blob, entry));
		}
		return files.filter(file => supportedExtensions.test(file.filename) && !/\.zip$/i.test(file.filename));
	}

	async function extractZipEntry(blob, entry) {
		const buffer = await blob.arrayBuffer();
		const view = new DataView(buffer);
		const header = entry.localOffset;
		if (view.getUint32(header, true) !== 0x04034b50) throw new Error("invalid ZIP file entry");
		const nameLength = view.getUint16(header + 26, true);
		const extraLength = view.getUint16(header + 28, true);
		const start = header + 30 + nameLength + extraLength;
		let extracted = blob.slice(start, start + entry.compressedSize);
		if (entry.method === 8) {
			if (typeof DecompressionStream === "undefined") throw new Error("ZIP decompression is unavailable in this browser");
			extracted = await new Response(extracted.stream().pipeThrough(
				new DecompressionStream("deflate-raw")
			)).blob();
		} else if (entry.method !== 0) {
			throw new Error("Unsupported ZIP compression method " + entry.method);
		}
		return { blob: extracted, filename: entry.filename };
	}

	function formatSize(bytes) {
		if (bytes >= 1024 * 1024) return (bytes / (1024 * 1024)).toFixed(1) + " MB";
		if (bytes >= 1024) return (bytes / 1024).toFixed(1) + " KB";
		return bytes + " B";
	}

	function safeName(value) {
		return String(value || "").replace(/[<>:"/\\|?*]/g, "_").trim();
	}

	function buildInstallPath(release) {
		const year = release.year || release.date?.match(/\d{4}/)?.[0] || "";
		const base = [year, release.name || ""].filter(Boolean).join(" - ");
		const subdirName = safeName(release.group ? base + " [" + release.group + "]" : base) || "release";
		const typeName = safeName(release.type);
		const rootPath = "/csdb-releases";
		const typePath = typeName ? rootPath + "/" + typeName : rootPath;
		return {
			rootPath,
			typePath,
			typeName,
			subdirName,
			subdirPath: typePath + "/" + subdirName
		};
	}

	async function createDirectory(parentPath, name) {
		const response = await fetch("/index.html?[DIR]&" + encodeURIComponent(parentPath)
			+ "&[MKDIR]&" + encodeURIComponent(name));
		if (!response.ok) throw new Error("Could not create " + parentPath + "/" + name);
	}

	async function createInstallDirectories(installPath) {
		await createDirectory("/", "csdb-releases");
		if (installPath.typeName) {
			await createDirectory(installPath.rootPath, installPath.typeName);
		}
		await createDirectory(installPath.typePath, installPath.subdirName);
	}

	async function uploadToPi(path, file) {
		const form = new FormData();
		form.append("xpath", path);
		form.append("diskimage", new File([file.blob], file.filename), file.filename);
		form.append("buttsubmit", "Upload Diskimage");
		const response = await fetch("/index.html", { method: "POST", body: form });
		const body = await response.text();
		if (!response.ok) {
			throw new Error("Pi1541 rejected " + file.filename + " (HTTP " + response.status + ")");
		}
		const uploadMessage = body.split("<script", 1)[0];
		const failure = uploadMessage.match(/(?:invalid filetype|file operation failed|Failed to write)/i);
		if (failure) throw new Error("Pi1541 could not save " + file.filename + ": " + failure[0]);
		if (!/successfully wrote/i.test(uploadMessage)) {
			throw new Error("Pi1541 did not confirm saving " + file.filename);
		}
	}

	async function mountFromPi(path) {
		const response = await fetch("/mount-imgs.html?[MOUNT]&" + encodeURIComponent(path));
		const body = await response.text();
		if (!response.ok) throw new Error("Pi1541 rejected mount request (HTTP " + response.status + ")");
		const failure = body.split("<script", 1)[0].match(/Failed to|Refusing to|No Image selected|Unknown image type/i);
		if (failure) throw new Error("Pi1541 could not mount " + path + ": " + failure[0]);
	}

	function showSearchError(error, provider) {
		setStatus(error.message + " (" + provider.name + ")", error.status === 403 ? "warning" : "danger");
	}

	function updateProvider() {
		const provider = providers[elements.provider.value];
		elements.providerHelp.textContent = provider.help;
		elements.results.replaceChildren();
		elements.resultsTable.hidden = true;
		elements.pagination.hidden = true;
		searchResults = [];
		currentPage = 1;
		if (elements.previewDialog.open) elements.previewDialog.close();
		setStatus("Ready to search " + provider.name + ".");
	}

	elements.form.addEventListener("submit", async event => {
		event.preventDefault();
		const query = elements.query.value.trim();
		const provider = providers[elements.provider.value];
		if (!query) return;
		elements.searchButton.disabled = true;
		elements.searchButton.textContent = "Searching...";
		setStatus("Searching " + provider.name + "...");
		try {
			const results = await provider.search(query);
			renderResults(results);
			const shown = Math.min(pageSize, results.length);
			setStatus(results.length > pageSize
				? "Results 1-" + shown + " of " + results.length + " from " + provider.name + "."
				: results.length + " result" + (results.length === 1 ? "" : "s") + " from " + provider.name + ".",
				results.length ? null : "warning");
		} catch (error) {
			renderResults([]);
			showSearchError(error, provider);
		} finally {
			elements.searchButton.disabled = false;
			elements.searchButton.textContent = "Search";
		}
	});

	elements.provider.addEventListener("change", updateProvider);
	elements.firstPage.addEventListener("click", () => setPage(1));
	elements.previousPage.addEventListener("click", () => setPage(currentPage - 1));
	elements.nextPage.addEventListener("click", () => setPage(currentPage + 1));
	elements.lastPage.addEventListener("click", () => setPage(Math.ceil(searchResults.length / pageSize)));
	elements.previewClose.addEventListener("click", () => elements.previewDialog.close());
	let previewPointerDownOutside = false;
	elements.previewDialog.addEventListener("pointerdown", event => {
		const bounds = elements.previewDialog.getBoundingClientRect();
		previewPointerDownOutside = event.target === elements.previewDialog &&
			(event.clientX < bounds.left || event.clientX > bounds.right ||
			event.clientY < bounds.top || event.clientY > bounds.bottom);
	});
	elements.previewDialog.addEventListener("pointerup", event => {
		const startedOutside = previewPointerDownOutside;
		previewPointerDownOutside = false;
		if (!startedOutside || event.target !== elements.previewDialog) return;
		const bounds = elements.previewDialog.getBoundingClientRect();
		const outside = event.clientX < bounds.left || event.clientX > bounds.right ||
			event.clientY < bounds.top || event.clientY > bounds.bottom;
		if (outside) elements.previewDialog.close();
	});
	updateProvider();
	fetch("/pistats.html")
		.then(response => {
			if (!response.ok) throw new Error("Network error");
			return response.text();
		})
		.then(html => elements.externalText.innerHTML = html)
		.catch(error => {
			elements.externalText.textContent = "Failed to load content.";
			console.error(error);
		});
}());
