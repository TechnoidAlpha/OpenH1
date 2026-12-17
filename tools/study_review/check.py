"""Check the local library in a headless browser after building it."""

import json
import os
from pathlib import Path

from playwright.sync_api import sync_playwright

root = Path(__file__).resolve().parents[2] / "build/studies"
url = (root / "index.html").as_uri()
groups = json.loads(
    (root / "catalog.js").read_text().removeprefix("const groups = ").rstrip(";\n")
)
for group in groups:
    for row in group["shots"]:
        if "playtest" in row:
            assert (root / row["playtest"]).is_file()
        for file in [group["page"], row.get("page", group["page"]), row["thumb"]]:
            assert (root / file.partition("#")[0]).is_file(), file
with sync_playwright() as p:
    browser = p.chromium.launch(
        executable_path=os.getenv("CHROMIUM", "/usr/bin/brave-origin"),
        args=["--disable-gpu", "--no-first-run"],
    )
    tab = browser.new_page(viewport={"width": 1100, "height": 630})
    tab.set_default_timeout(6000)
    errors = []
    tab.on("pageerror", lambda e: errors.append(str(e)))
    tab.goto(url + "#pistol-daylight")
    assert tab.evaluate("scale===1 && x===0 && y===0")
    assert tab.locator("#compare").get_attribute("aria-pressed") == "true"
    assert tab.locator("#line").is_visible()
    imported = tab.locator("#hideImported")
    assert tab.locator(".subject input:checked").count() == 3
    for name in ("Assault rifle", "Pistol", "Shotgun"):
        assert tab.get_by_label(name + " imported", exact=True).is_checked()
    imported.check()
    assert tab.locator("h1").text_content() == "Sniper"
    assert tab.locator(".subject input:checked").count() == 0
    assert tab.get_by_label("Plasma pistol imported", exact=True).is_visible()
    tab.keyboard.press("ArrowLeft")
    assert tab.locator("h1").text_content() not in ("Pistol", "Shotgun")
    tab.keyboard.press("ArrowRight")
    assert tab.locator("h1").text_content() == "Sniper"
    tab.get_by_label("Sniper imported", exact=True).click()
    tab.reload()
    assert imported.is_checked()
    assert tab.get_by_label("Sniper imported", exact=True).count() == 0
    imported.uncheck()
    assert tab.get_by_label("Sniper imported", exact=True).is_checked()
    tab.get_by_label("Sniper imported", exact=True).click()
    tab.goto(url + "#pistol-daylight")
    tab.keyboard.press("g")
    assert tab.locator("#mono").get_attribute("aria-pressed") == "true"
    for plane in ("#base", "#new"):
        assert tab.locator(plane).evaluate("e=>getComputedStyle(e).filter") == "grayscale(1)"
    tab.locator("#mono").click()
    assert tab.locator("#base").evaluate("e=>getComputedStyle(e).filter") == "none"
    tab.locator("#detail").click()
    detail = tab.evaluate("scale")
    assert detail > 1
    tab.reload()
    tab.wait_for_function('frame.style.visibility==="visible"')
    assert tab.evaluate("scale") == detail
    tab.keyboard.press("ArrowDown")
    assert tab.evaluate("scale") == detail
    tab.keyboard.press("ArrowUp")
    tab.locator("#fit").click()
    assert tab.evaluate("scale===1 && x===0 && y===0")
    tab.evaluate("checkLibrary()")
    tab.wait_for_function("!document.getElementById('revisionCheck')")
    assert tab.locator("#update").is_hidden()
    # A changed render should be discoverable both before and after reload.
    # Simulate pending revisions and then a previously seen, older version.
    assert tab.locator(".fresh").count() == 0
    tab.evaluate("""() => {
      const item=groups.find(g=>g.name==='Ghost');
      const versions=Object.fromEntries(item.shots.map(s=>[s.id,s.render]));
      versions['ghost-seat']='pending';
      checkRevision('changed', {Ghost:versions});
    }""")
    assert tab.locator('#library button:has-text("Ghost") .fresh').count() == 1
    tab.locator("#query").fill("Pelican")
    tab.locator("#dismiss").click()
    assert tab.locator("#dismiss").is_hidden()
    assert tab.locator("#update").is_visible()
    assert tab.evaluate("localStorage.getItem('studySeen:ghost-seat')") == "pending"
    tab.locator("#query").fill("")
    assert tab.locator(".fresh").count() == 0
    tab.evaluate("""() => {
      localStorage.setItem('studySeen:ghost-seat','older');
      localStorage.setItem('studySeen:ghost-detail','older');
    }""")
    assert tab.locator("#update").is_visible()
    with tab.expect_navigation():
        tab.locator("#update").click()
    assert tab.url.endswith("#pistol-daylight")
    assert tab.locator("#update").is_hidden()
    tab.wait_for_function('frame.style.visibility==="visible"')
    tab.goto(url + "#ghost-daylight")
    tab.wait_for_function('frame.style.visibility==="visible"')
    assert tab.locator("#shots .fresh").count() == 2
    tab.locator('#shots button:has-text("Detail")').click()
    tab.wait_for_function('frame.style.visibility==="visible"')
    assert tab.locator("#shots .fresh").count() == 1
    tab.reload()
    tab.wait_for_function('frame.style.visibility==="visible"')
    assert tab.locator("#shots .fresh").count() == 1
    tab.goto(url + "#ghost-seat")
    tab.wait_for_function('frame.style.visibility==="visible"')
    assert tab.locator("#shots .fresh").count() == 0
    assert tab.locator('#library button:has-text("Ghost") .fresh').count() == 0
    tab.evaluate("localStorage.setItem('studySeen:ghost-detail','old')")
    tab.reload()
    tab.locator("#dismiss").click()
    tab.reload()
    tab.wait_for_function('frame.style.visibility==="visible"')
    assert tab.locator(".fresh").count() == 0
    assert tab.locator("#dismiss").is_hidden()
    for key in ("relit", "clay"):
        shot = next((s for g in groups for s in g["shots"] if s.get(key)), None)
        if not shot:
            continue
        tab.goto(url + "#" + shot["id"])
        tab.locator("#refs").select_option(value=shot[key])
        tab.wait_for_function('frame.style.visibility==="visible"')
        assert tab.locator("#base img").get_attribute("src") == shot[key]
        assert tab.locator("#new img").get_attribute("src") == shot["study"]
        assert tab.locator("#referenceImage").get_attribute("href") == shot[key]
        assert tab.locator("#source").get_attribute("href") == shot.get("fullStudy", shot["study"])
    for shot in next(g["shots"] for g in groups if g["name"] == "Pistol"):
        tab.goto(url + "#" + shot["id"])
        tab.wait_for_function('frame.style.visibility==="visible"')
        assert tab.locator("#new img").get_attribute("src") == shot["study"]
        assert tab.locator("#source").get_attribute("href") == shot["study"]
        assert tab.locator("#right").text_content() == "Study · " + shot["revision"]
        tab.keyboard.down("Space")
        assert tab.locator("#left").text_content() == "Classic"
        assert tab.locator("#base img").get_attribute("src") == shot["original"]
        assert tab.locator("#right").is_hidden()
        tab.keyboard.up("Space")
    tab.keyboard.press("ArrowDown")
    assert tab.locator("h1").text_content() == "Shotgun"
    tab.keyboard.press("ArrowDown")
    assert tab.locator("h1").text_content() == "Sniper"
    tab.keyboard.press("/")
    tab.keyboard.type("fern")
    tab.keyboard.press("Enter")
    assert tab.locator("h1").text_content() == "Ferns & shrubs"
    tab.keyboard.press("/")
    tab.keyboard.press("Escape")
    assert tab.locator("#compare").get_attribute("aria-pressed") == "true"
    tab.keyboard.press("w")
    assert tab.locator("#after").get_attribute("aria-pressed") == "true"
    tab.keyboard.press("w")
    tab.keyboard.down("Space")
    assert tab.locator("#before").get_attribute("aria-pressed") == "true"
    tab.keyboard.up("Space")
    assert tab.locator("#compare").get_attribute("aria-pressed") == "true"
    for width, height in [(390, 760), (1536, 850)]:
        tab.set_viewport_size({"width": width, "height": height})
        for group in groups:
            for row in group["shots"]:
                if "playtest" in row:
                    tab.goto(url + "#" + row["id"])
                    tab.wait_for_function('frame.style.visibility==="visible"')
                    assert tab.locator("#playtest").get_attribute("href") == row["playtest"]
                    assert row["ref"] in tab.locator("#left").text_content()
                    if "bridge-pt/" in row["study"]:
                        assert row["ref"] == "Game PT · beta replay"
                        assert "bridge-pt/stock" in row["original"]
                    else:
                        assert "offline CPU" in row["ref"]
                    assert tab.locator("#playtest").evaluate("e=>e.getBoundingClientRect().right<=innerWidth")
        tab.goto(url + "#grass-bank-grass-bank")
        assert tab.locator("#playtest").is_hidden()
        tab.locator("#motion").click()
        tab.wait_for_function("video.currentTime>0")
        tab.locator("#motion").click()
        assert tab.evaluate("document.documentElement.scrollWidth<=innerWidth")
        tab.goto(url + "#pistol-daylight")
        tab.locator("#refs").select_option(index=1)
        tab.wait_for_function('frame.style.visibility==="visible"')
        assert tab.locator("#base img").get_attribute("src").endswith("pistolstock.png")
        tab.locator("#fit").click()
        assert tab.evaluate("scale===2")
        tab.keyboard.press("ArrowRight")
        assert tab.evaluate("scale===2")
        tab.locator("#fit").click()
        assert tab.evaluate("scale===1")
    result = tab.evaluate("""async()=>{
      for(const s of all){
        openShot(s);
        const ref=document.getElementById('referenceImage');
        if(ref.hidden===!!s.original || ref.getAttribute('href')!==(s.original||null))throw Error(s.id);
        if(document.getElementById('source').getAttribute('href')!==(s.fullStudy||s.study))throw Error(s.id);
        await Promise.all([s.original,s.study,s.stock,s.prior,s.relit,s.clay,s.flatPigment,s.materialRegions,s.layer,s.fullStudy,s.thumb].filter(Boolean).map(async file=>{
          const im=new Image(); im.src=file; await im.decode();
          if(!im.naturalWidth)throw Error(file);
        }));
        if(s.clip){
          play(true);
          await new Promise((ok,bad)=>{video.onloadeddata=ok;video.onerror=bad});
          play(false);
        }
      }
      return all.length;
    }""")
    assert not errors, errors
    print(
        result, "views decoded. Navigation, references, clips and mobile layout passed."
    )
    browser.close()
