import XCTest
@testable import BmoeKit

/// The chat's client side: the shapes of docs/agent.md as the server sends them, the transcript
/// the events build, Answer again, and the move of the conversations this app used to keep to the
/// server.
final class ConversationTests: XCTestCase {
    private func json(_ s: String) throws -> JSON { try JSON(parsing: s) }

    // MARK: decoding the contract

    func testDecodesConversationListAndTimes() throws {
        let list = ConversationSummary.list(try json(#"""
            [{"id":"c1","title":"Fix the build","state":"running","updated":1761580800},
             {"id":"c2","updated":"2026-10-27T10:00:00Z"},
             {"id":"c3","updated":1761580800000}]
            """#))
        XCTAssertEqual(list.count, 3)
        XCTAssertEqual(list[0].state, "running")
        XCTAssertTrue(list[0].busy)
        XCTAssertEqual(list[0].updated, Date(timeIntervalSince1970: 1_761_580_800))
        XCTAssertEqual(list[2].updated, Date(timeIntervalSince1970: 1_761_580_800), "milliseconds read as such")
        XCTAssertNotNil(list[1].updated)
        // Missing fields read as their defaults.
        XCTAssertEqual(list[1].state, "idle")
        XCTAssertFalse(list[1].busy)
        XCTAssertEqual(list[1].displayTitle, "Untitled conversation")
    }

    func testDecodesEveryItemKind() throws {
        let c = ServerConversation(try json(#"""
            {"id":"c","title":"t","items":[
              {"id":"1","kind":"user","text":"hi"},
              {"id":"2","kind":"assistant","text":"**ok**","reasoning":"hmm","streaming":true},
              {"id":"5","kind":"notice","text":"Context nearly full","level":"warn"},
              {"id":"6","kind":"later"}]}
            """#))
        XCTAssertEqual(c.items.map(\.kind), [.user, .assistant, .notice, .other])
        XCTAssertEqual(c.items[1].reasoning, "hmm")
        XCTAssertTrue(c.items[1].streaming)
        XCTAssertEqual(c.items[2].level, "warn")
    }

    func testAUserItemCarriesItsImages() throws {
        let c = ServerConversation(try json(#"""
            {"id":"c","items":[
              {"id":"1","kind":"user","text":"what is this?","images":["data:image/png;base64,AAAA","data:image/jpeg;base64,BBBB"]},
              {"id":"2","kind":"user","text":"plain"}]}
            """#))
        XCTAssertEqual(c.items[0].images, ["data:image/png;base64,AAAA", "data:image/jpeg;base64,BBBB"])
        XCTAssertEqual(c.items[1].images, [], "a message without the key reads as words only")
    }

    // MARK: the bodies

    func testMessageBodyCarriesImagesOnlyWhenThereAreAny() {
        XCTAssertEqual(Transcript.messageBody(text: "hi"), ["text": "hi"])
        XCTAssertEqual(Transcript.messageBody(text: "look", images: ["data:image/png;base64,AAAA"]),
                       ["text": "look", "images": ["data:image/png;base64,AAAA"]])
        XCTAssertEqual(Transcript.messageBody(text: "hi", think: false), ["text": "hi", "think": false])
    }

    func testEditBodyResendsTheImagesUnchanged() {
        XCTAssertEqual(Transcript.editBody(item: "3", text: "again?"), ["item": "3", "text": "again?"])
        XCTAssertEqual(Transcript.editBody(item: "3", text: "again?", images: ["data:image/png;base64,AAAA"]),
                       ["item": "3", "text": "again?", "images": ["data:image/png;base64,AAAA"]])
    }

    // MARK: the attachment rules

    func testAttachmentRulesAreTheWebComposers() {
        XCTAssertEqual(ImageAttachments.maxImages, 8)
        XCTAssertEqual(ImageAttachments.maxBytes, 16 * 1024 * 1024)
        XCTAssertNil(ImageAttachments.accept(mime: "image/png", bytes: 1024, count: 0))
        XCTAssertNil(ImageAttachments.accept(mime: "IMAGE/HEIC", bytes: ImageAttachments.maxBytes, count: 7))
        XCTAssertEqual(ImageAttachments.accept(mime: "application/pdf", bytes: 10, count: 0), "Only images can be attached")
        XCTAssertEqual(ImageAttachments.accept(mime: nil, bytes: 10, count: 0), "Only images can be attached")
        XCTAssertEqual(ImageAttachments.accept(mime: "image/png", bytes: ImageAttachments.maxBytes + 1, count: 0),
                       "An image can be at most 16 MB")
        XCTAssertEqual(ImageAttachments.accept(mime: "image/png", bytes: 10, count: 8), "At most 8 images go in one message")
    }

    func testDataURLRoundTripsWithTheFallbackType() {
        let bytes = Data([0xFF, 0xD8, 0xFF, 0xE0, 0x00])
        let url = ImageAttachments.dataURL(mime: "image/png", data: bytes)
        XCTAssertEqual(url, "data:image/png;base64,/9j/4AA=")
        XCTAssertFalse(url.contains("\n"), "base64 on one line")
        XCTAssertEqual(ImageAttachments.dataURL(mime: nil, data: bytes), "data:image/jpeg;base64,/9j/4AA=")
        XCTAssertEqual(ImageAttachments.dataURL(mime: "", data: bytes), "data:image/jpeg;base64,/9j/4AA=")
        let back = ImageAttachments.decode(dataURL: url)
        XCTAssertEqual(back?.mime, "image/png")
        XCTAssertEqual(back?.data, bytes)
        XCTAssertNil(ImageAttachments.decode(dataURL: "https://x/y.png"))
        XCTAssertNil(ImageAttachments.decode(dataURL: "data:image/png,notbase64"))
    }

    // MARK: the transcript

    func testItemUpsertsInPlaceAndAppendsInOrder() throws {
        var t = Transcript(conversation: "c")
        XCTAssertTrue(t.apply(event: "item", data: try json(#"{"conversation":"c","item":{"id":"1","kind":"user","text":"hi"}}"#)))
        t.apply(event: "item", data: try json(#"{"conversation":"c","item":{"id":"2","kind":"assistant","text":"","streaming":true}}"#))
        t.apply(event: "item", data: try json(#"{"conversation":"c","item":{"id":"3","kind":"notice","text":"n"}}"#))
        t.apply(event: "item", data: try json(#"{"conversation":"c","item":{"id":"2","kind":"assistant","text":"x"}}"#))
        XCTAssertEqual(t.items.map(\.id), ["1", "2", "3"], "a changed item stays where it first appeared")
        XCTAssertEqual(t.items[1].text, "x")
        XCTAssertFalse(t.items[1].streaming)
    }

    func testDeltaAppendsAndStartsAnUnknownItem() throws {
        var t = Transcript(conversation: "c", items: [ConversationItem(id: "a", kind: .assistant, text: "Hel", streaming: true)])
        t.apply(event: "delta", data: try json(#"{"conversation":"c","item":"a","text":"lo"}"#))
        t.apply(event: "delta", data: try json(#"{"conversation":"c","item":"a","reasoning":"think"}"#))
        XCTAssertEqual(t.items[0].text, "Hello")
        XCTAssertEqual(t.items[0].reasoning, "think")
        t.apply(event: "delta", data: try json(#"{"conversation":"c","item":"b","text":"new"}"#))
        XCTAssertEqual(t.items.last, ConversationItem(id: "b", kind: .assistant, text: "new", streaming: true))
        // The whole item, when it lands, replaces what the deltas built.
        t.apply(event: "item", data: try json(#"{"conversation":"c","item":{"id":"b","kind":"assistant","text":"new!","streaming":false}}"#))
        XCTAssertEqual(t.items.last?.text, "new!")
        XCTAssertEqual(t.items.last?.streaming, false)
    }

    func testOtherConversationsEventsAreIgnored() throws {
        var t = Transcript(conversation: "c")
        XCTAssertFalse(t.apply(event: "item", data: try json(#"{"conversation":"d","item":{"id":"1","kind":"user","text":"x"}}"#)))
        XCTAssertFalse(t.apply(event: "delta", data: try json(#"{"conversation":"d","item":"1","text":"x"}"#)))
        XCTAssertFalse(t.apply(event: "state", data: try json(#"{"conversation":"c"}"#)))
        XCTAssertTrue(t.items.isEmpty)
    }

    func testTruncateDropsTheItemAndWhatFollows() {
        var t = Transcript(conversation: "c", items: ["1", "2", "3"].map { ConversationItem(id: $0, kind: .user) })
        t.truncate(from: "2")
        XCTAssertEqual(t.items.map(\.id), ["1"])
    }

    func testConversationEventsUpdateTheList() throws {
        var list = [ConversationSummary(id: "a", title: "old", state: "idle")]
        let row = ConversationList.apply(&list, event: try json(#"{"id":"a","title":"new","state":"running","updated":10}"#))
        XCTAssertEqual(row?.state, "running")
        XCTAssertEqual(list[0].title, "new")
        XCTAssertEqual(list[0].updated, Date(timeIntervalSince1970: 10))
        ConversationList.apply(&list, event: try json(#"{"id":"b","title":"from elsewhere","state":"running"}"#))
        XCTAssertEqual(list.map(\.id), ["b", "a"])
    }

    // MARK: Answer again

    func testAnswerAgainSitsOnTheLastWholeAnswerAndResendsTheLastQuestion() throws {
        var t = Transcript(conversation: "c", items: [
            ConversationItem(id: "1", kind: .user, text: "q"), ConversationItem(id: "2", kind: .assistant, text: "a"),
            ConversationItem(id: "3", kind: .user, text: "again?"), ConversationItem(id: "4", kind: .assistant, text: "b"),
            ConversationItem(id: "5", kind: .notice, text: "slow"),
        ])
        // A notice after the answer does not move it; only the last answer carries it.
        XCTAssertEqual(t.answerAgainOn, "4")
        XCTAssertEqual(t.lastUser?.id, "3")
        XCTAssertEqual(t.lastUser?.text, "again?")
        // The edit route resends the question as it was, and the screen drops it and what follows.
        XCTAssertEqual(Transcript.editBody(item: "3", text: "again?"), ["item": "3", "text": "again?"])
        t.truncate(from: "3")
        XCTAssertEqual(t.items.map(\.id), ["1", "2"])
    }

    func testNoAnswerAgainWhileStreamingOrWithoutAQuestion() {
        let user = ConversationItem(id: "1", kind: .user, text: "q")
        XCTAssertNil(Transcript(conversation: "c", items: [user, ConversationItem(id: "2", kind: .assistant, streaming: true)]).answerAgainOn)
        XCTAssertNil(Transcript(conversation: "c", items: [user, ConversationItem(id: "2", kind: .assistant, text: "a"),
                                                           ConversationItem(id: "3", kind: .user)]).answerAgainOn,
                     "a question waiting for its answer")
        XCTAssertNil(Transcript(conversation: "c", items: [ConversationItem(id: "1", kind: .assistant, text: "a")]).answerAgainOn)
        XCTAssertNil(Transcript(conversation: "c").answerAgainOn)
    }

    // MARK: the migration

    private final class FakeServer: ConversationImporting, @unchecked Sendable {
        var keepItems = true
        var posted: [JSON] = []
        var deleted: [String] = []

        func importConversation(_ body: JSON) async throws -> JSON {
            posted.append(body)
            var answer: [String: JSON] = ["id": .string("srv\(posted.count)"), "title": body["title"]]
            if keepItems { answer["items"] = body["items"] }
            return .object(answer)
        }

        func deleteConversation(id: String) async throws { deleted.append(id) }
    }

    private func storeWithOne() throws -> (ConversationStore, URL) {
        let dir = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        let store = ConversationStore(directory: dir)
        var c = Conversation(messages: [ChatMessage(role: .user, content: "Which?\nA) x\nB) y")])
        c.messages.append(ChatMessage(role: .assistant, content: "", choices: [ChoiceScore(label: "A", text: "x", probability: 0.75),
                                                                                 ChoiceScore(label: "B", text: "y", probability: 0.25)], best: 0))
        c.messages.append(ChatMessage(role: .user, content: "thanks"))
        c.messages.append(ChatMessage(role: .assistant, content: "welcome", reasoning: "r"))
        try store.save(c)
        try store.save(Conversation()) // an empty one: nothing to move
        return (store, dir)
    }

    func testMigrationMovesAndDeletesTheLocalCopy() async throws {
        let (store, dir) = try storeWithOne()
        defer { try? FileManager.default.removeItem(at: dir) }
        let server = FakeServer()
        let out = await ConversationMigration.run(store: store, client: server)
        XCTAssertEqual(out, .init(moved: 1, kept: 0))
        XCTAssertTrue(store.list().isEmpty)
        XCTAssertEqual(server.posted.count, 1)
        let items = server.posted[0]["items"].array ?? []
        XCTAssertEqual(items.map { $0["kind"].string ?? "" }, ["user", "assistant", "user", "assistant"])
        XCTAssertEqual(items[1]["text"].string, "A) x: 75%\nB) y: 25%\nPicked A) x")
        XCTAssertEqual(items[3]["text"].string, "welcome")
        XCTAssertEqual(server.posted[0]["title"].string, "Which?")
    }

    func testMigrationKeepsTheLocalCopyWhenTheServerDroppedTheItems() async throws {
        let (store, dir) = try storeWithOne()
        defer { try? FileManager.default.removeItem(at: dir) }
        let server = FakeServer()
        server.keepItems = false
        let out = await ConversationMigration.run(store: store, client: server)
        XCTAssertEqual(out, .init(moved: 0, kept: 1))
        XCTAssertEqual(store.list().count, 1, "nothing is lost on a server that ignores items")
        XCTAssertEqual(server.deleted, ["srv1"], "the empty conversation it made is removed again")
    }

    // The system prompt is shown as the server sent it, with its cost when a model counted it (#625).
    func testSystemPromptReadsTextTokensAndExternal() throws {
        let p = SystemPrompt(try JSON(parsing: #"{"text":"You are a coding agent.\n\nBe brief.","own":"Be brief.","tokens":153,"external":false}"#))
        XCTAssertEqual(p.text, "You are a coding agent.\n\nBe brief.")
        XCTAssertEqual(p.own, "Be brief.")
        XCTAssertEqual(p.added, p.text)
        XCTAssertEqual(SystemPrompt(try JSON(parsing: #"{"text":"Be brief.","own":"Be brief.","tokens":3,"external":false}"#)).added, "")
        XCTAssertEqual(ConversationSummary(try JSON(parsing: #"{"id":"c1","system":"Be brief."}"#)).system, "Be brief.")
        XCTAssertEqual(p.tokens, 153)
        XCTAssertFalse(p.external)
        XCTAssertNil(SystemPrompt(try JSON(parsing: #"{"text":"x","tokens":null,"external":false}"#)).tokens)
        XCTAssertTrue(SystemPrompt(try JSON(parsing: #"{"text":"","tokens":null,"external":true}"#)).external)
    }
}

final class PrefillTests: XCTestCase {
    func testThePrefillEventDrawsTheBarUntilTheAnswerStarts() {
        var t = Transcript(conversation: "c")
        let ev: JSON = .object(["conversation": .string("c"), "total": .int(1000), "cached": .int(200), "processed": .int(400)])
        t.apply(event: "prefill", data: ev)
        XCTAssertEqual(t.prefill?.share ?? 0, 0.5, accuracy: 1e-9)
        XCTAssertTrue(t.prefill?.worthABar ?? false)
        // Another conversation's prefill changes nothing here.
        t.apply(event: "prefill", data: .object(["conversation": .string("other"), "total": .int(10), "cached": .int(0), "processed": .int(0)]))
        XCTAssertEqual(t.prefill?.total, 1000)
        // The answer's first piece ends it.
        t.apply(event: "delta", data: .object(["conversation": .string("c"), "item": .string("a"), "text": .string("Hi")]))
        XCTAssertNil(t.prefill)
        XCTAssertFalse(Prefill(total: 300, cached: 300, processed: 0).reading)
    }
}
