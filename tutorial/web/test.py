import argparse
from functools import partial
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from threading import Thread

from playwright.sync_api import expect, sync_playwright


class Site(SimpleHTTPRequestHandler):
    def log_message(self, *arguments):
        pass


def key(page, path):
    return page.locator(f'#inspector [data-key="{path}"]')


def state(page, name, value):
    expect(key(page, "/lib/browser/state/" + name).locator(".key-value")).to_have_text(str(value))


def counter(page):
    display = page.locator("#display")
    editor = page.locator("#editor")
    identifier = page.locator("#vid")
    expect(identifier).to_have_value("1")
    source = editor.input_value()
    assert source == Path(__file__).with_name("01-counter.kv").read_text()
    expect(display.locator("#count")).to_have_text("0")
    display.locator("#add").click()
    state(page, "count", 1)
    page.locator("#pause").click()
    expect(page.locator("#pause")).to_be_disabled()
    expect(page.locator("#resume")).to_be_enabled()
    thread = "/vthread/@uint64:1/"
    expect(key(page, thread + "‥status").locator(".key-value")).to_have_text("paused")
    expect(key(page, thread + "‥ready")).to_have_count(1)
    display.locator("#add").evaluate("button => button.click()")
    state(page, "count", 1)
    changed = source.replace('"+1"', '"点击 +2"').replace('"page/increment", 1', '"page/increment", 2')
    editor.fill(changed)
    page.locator("#run").click()
    expect(identifier).to_have_value("2")
    expect(identifier.locator("option")).to_have_text(["1 · paused", "2 · running"])
    expect(display.locator("#add")).to_have_text("点击 +2")
    state(page, "count", 0)
    display.locator("#add").click()
    state(page, "count", 2)
    identifier.select_option("1")
    expect(editor).to_have_value(source)
    state(page, "count", 1)
    expect(page.locator("#execution")).to_have_text("paused")
    editor.fill(changed)
    page.locator("#resume").click()
    expect(identifier).to_have_value("1")
    expect(display.locator("#add")).to_have_text("+1")
    expect(key(page, thread + "‥ready")).to_have_count(0)
    expect(identifier.locator("option")).to_have_text(["1 · running", "2 · running"])
    display.locator("#add").click()
    display.locator("#add").click()
    state(page, "count", 3)
    identifier.select_option("2")
    expect(editor).to_have_value(changed)
    state(page, "count", 2)
    expect(key(page, thread)).to_have_count(0)
    editor.fill(source.replace("count = 0", "count = 9007199254740993"))
    editor.press("Control+Enter")
    expect(identifier).to_have_value("3")
    expect(display.locator("#count")).to_have_text("9007199254740993")
    display.locator("#add").click()
    state(page, "count", 9007199254740994)
    increment = "/lib/browser/state/count = /lib/browser/state/count + *step"
    editor.fill(source.replace(increment, "if (/lib/browser/state/count < 1) { " + increment + " }"))
    page.locator("#run").click()
    expect(identifier).to_have_value("4")
    display.locator("#add").click()
    count = key(page, "/lib/browser/state/count")
    state(page, "count", 1)
    assert "written" in count.get_attribute("class")
    display.locator("#add").click()
    state(page, "count", 1)
    assert "written" not in count.get_attribute("class")
    assert "written" in key(page, "/lib/browser/document/").get_attribute("class")
    for original, replacement in [
        ("on wasm32", "on cpu"),
        ("/lib/browser/document/", "/document/"),
        ('"page/increment"', '"page/missing"'),
        ('"button"', '"script"'),
        ('_text("add"', '_text("run"'),
    ]:
        editor.fill(source.replace(original, replacement))
        page.locator("#run").click()
        expect(page.locator("#execution")).to_have_text("error")
        expect(display.locator('[role="alert"]')).not_to_be_empty()
        expect(page.locator("#resume")).to_be_disabled()
        expect(page.locator("#pause")).to_be_disabled()
        if original == "on wasm32":
            expect(identifier.locator("option")).to_have_count(4)
            expect(identifier).to_have_value("")
        identifier.select_option("2")
        state(page, "count", 2)
    expect(page.locator("#run")).to_have_text("run")


def checklist(page):
    page.locator('#files a[href$="02-checklist.kv"]').click()
    check = page.locator("#display #confirm")
    check.check()
    state(page, "ready", "true")
    expect(page.locator("#display #status")).to_have_text("1")
    check.uncheck()
    state(page, "ready", "false")
    expect(page.locator("#vid option")).to_have_count(1)
    first = page.locator("#vid").input_value()
    page.locator("#run").click()
    expect(page.locator("#vid option")).to_have_count(2)
    assert int(page.locator("#vid").input_value()) > int(first)
    page.locator("#vid").select_option(first)
    state(page, "ready", "false")


def order(page):
    display = page.locator("#display")

    def expect_price(quantity, total):
        for name, number in (("quantity", quantity), ("total", total)):
            state(page, name, number)
            expect(display.locator("#" + name)).to_have_text(str(number))

    expect_price(1, 129)
    display.locator("#add").click()
    expect_price(2, 258)
    display.locator("#gift").check()
    expect_price(2, 266)
    display.locator("#remove").click()
    expect_price(1, 137)
    display.locator("#remove").press("Enter")
    expect_price(1, 137)
    assert "written" in key(page, "/lib/browser/state/quantity").get_attribute("class")
    display.locator("#gift").uncheck()
    display.locator("#add").evaluate("button => {for (let i = 0; i < 115; ++i) button.click()}")
    expect_price(99, 12771)


def loop(page):
    page.goto("/zh/tutorial/#/cpu/03-control/while.kv")
    expect(page.locator("#execution")).to_have_text("done")
    source = """def test() -> () {
    i:int64 = 0
    println("start")
    while (i < 3500) { i = i + 1 }
    println(i)
}"""
    page.locator("#editor").fill(source)
    page.locator("#run").click()
    thread = "/vthread/@uint64:2/"
    index = key(page, thread + "@uint32:1/i").locator(".key-value")
    index.wait_for()
    page.locator("#pause").click()
    current = int(index.text_content())
    assert 0 < current < 3500
    position = key(page, thread + "‥pc").locator(".key-value")
    assert position.text_content().startswith("[1,")
    expect(page.locator("#display pre")).to_have_text("start")
    page.locator("#vid").select_option("1")
    expect(page.locator("#execution")).to_have_text("done")
    expect(page.locator("#resume")).to_be_disabled()
    page.locator("#vid").select_option("2")
    expect(index).to_have_text(str(current))
    expect(page.locator("#execution")).to_have_text("paused")
    page.locator("#resume").click()
    expect(page.locator("#execution")).to_have_text("done", timeout=15000)
    expect(page.locator("#vid option")).to_have_text(["1 · done", "2 · done"])
    assert page.locator("#display pre").text_content() == "start\n3500\n"
    expect(key(page, thread + "‥ready")).to_have_count(0)
    page.locator("#editor").fill("def test() -> () { a:int64 = 1 ÷ 0 }")
    page.locator("#run").click()
    expect(page.locator("#execution")).to_have_text("error")
    expect(page.locator("#resume")).to_be_disabled()
    expect(page.locator("#display [role=alert]")).to_contain_text("/lib/test/.text/")


def standard_languages(page):
    page.goto("/zh/tutorial/#/cpu/13-stdlib/math/functions.kv")
    expect(page.locator("#filename")).to_have_text("cpu/13-stdlib/math/functions.kv")
    expect(page.locator("#execution")).to_have_text("done")
    page.locator("#editor").fill("""def test() -> () {
    println(gcd(24, 36))
    打印行(最大公约数(24, 36))
    imprimir_línea(máximo_común_divisor(24, 36))
    afficher_ligne(plus_grand_commun_diviseur(24, 36))
    печатать_строку(наибольший_общий_делитель(24, 36))
    اطبع_سطرا(القاسم_المشترك_الأكبر(24, 36))
    行を表示(最大公約数(24, 36))
    पंक्ति_छापें(महत्तम_समापवर्तक(24, 36))
    ZeileAusgeben(größterGemeinsamerTeiler(24, 36))
    imprimir_linha(máximo_divisor_comum(24, 36))
}""")
    page.locator("#run").click()
    expect(page.locator("#display pre")).to_have_text("12\n" * 10)
    expect(page.locator("#execution")).to_have_text("done")


def interpreted_examples(page):
    entries = page.evaluate("JSON.parse(document.getElementById('previews').textContent).previews")
    programs = [(path + ".kv", data["expected"]) for path, data in entries.items() if "dependencies" in data]
    assert programs
    for path, expected in programs:
        page.evaluate("path => { location.hash = '/' + path; }", path)
        page.wait_for_function("""path => document.querySelector('#filename').textContent === path &&
                                  ['done', 'error'].includes(document.querySelector('#execution').textContent)""", arg=path)
        output = page.locator("#display pre").first.text_content().rstrip()
        lines = [line for line in output.splitlines() if not line.startswith(("__bench_ns:", "__bench_us:"))]
        assert "\n".join(lines) == expected, (path, expected, lines)
    print(f"Verified {len(programs)} interpreted examples in Chrome")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--compare-native", action="store_true")
    arguments = parser.parse_args()
    directory = Path(__file__).resolve().parents[2] / "site/dist"
    assert (directory / "tutorial/index.html").exists(), "Build the site first"
    with ThreadingHTTPServer(("127.0.0.1", 0), partial(Site, directory=directory)) as server, sync_playwright() as playwright:
        Thread(target=server.serve_forever, daemon=True).start()
        browser = playwright.chromium.launch(channel="chrome")
        page = browser.new_page(base_url=f"http://127.0.0.1:{server.server_port}")
        errors = []
        page.on("pageerror", lambda error: errors.append(str(error)))
        page.on("response", lambda response: errors.append(response.url) if response.status >= 400 else None)
        page.goto("/zh/tutorial/#/web/01-counter.kv")
        counter(page)
        checklist(page)
        page.locator('#groups a[href*="/webserver/"]').click()
        expect(page.locator("#controls")).to_be_hidden()
        expect(page.locator("#vid option")).to_have_count(0)
        page.set_viewport_size({"width": 390, "height": 844})
        page.emulate_media(color_scheme="dark")
        page.goto("/tutorial/#/web/03-order.kv")
        order(page)
        assert page.evaluate("document.documentElement.scrollWidth <= innerWidth")
        page.set_viewport_size({"width": 1280, "height": 800})
        loop(page)
        standard_languages(page)
        interpreted_examples(page)
        if arguments.compare_native:
            from numerics import compare
            compare(page)
        assert not errors, errors
        browser.close()
        server.shutdown()
    print("Browser tutorials passed")


if __name__ == "__main__":
    main()
