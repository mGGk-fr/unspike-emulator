# AI in UnSpike

This page explains how artificial intelligence is used to build UnSpike, and the rules that apply to anyone who uses it in this repository. It exists so that users and contributors know exactly how the code came to be.

## Designed by a human, implemented by AI

UnSpike is thought and designed by a human, and implemented by AI. The maintainer decides what UnSpike is and is not: its goals, its architecture, how it treats Stern's software and the user's card, which games and tables it supports, and what is good enough to ship. An AI coding agent ([Claude Code](https://claude.com/claude-code), by Anthropic) writes most of the code, the documentation and the website from those decisions, and it does the investigation that goes with them: reading logs, tracing the guest's behaviour, trying fixes. The maintainer reviews the result, runs it on real card images and real tables, and decides what gets committed. Nothing reaches the repository without a human choosing to commit it, and the maintainer answers for every line, whoever typed it.

## How to tell

- Every commit written with an AI agent carries a `Co-Authored-By:` trailer naming the model, for example `Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>`. Almost every commit in this repository has one.
- The commit's author is always the human who reviewed it and chose to commit it.
- Briefs written for AI agents live in `docs/` and say so in their first lines, for example [docs/agent-brief-add-card.md](docs/agent-brief-add-card.md). They are kept in the repository so that anyone can read what the agent was told.

## Rules

These rules apply to the maintainer and to every contributor, whatever tool they use.

1. **A human is responsible.** You may use AI to write code, docs or pages, but you submit only what you have read, understood and tested. "The AI wrote it" is never an excuse for a bug or for anything that breaks the rules below.
2. **Say so.** A commit or pull request written with AI help carries a `Co-Authored-By:` trailer naming the model, or says so in its description. Do not hide it, and do not credit an AI for work it did not do.
3. **The project's rules bind the AI too.** Everything in the README's [Rules for contributors](README.md#rules-for-contributors) applies to AI-written work exactly as it applies to yours. Above all: no Stern code, images or data in the repository, in committed logs or on published pages, and nothing that distributes or transforms Stern code. Check `git status` and the diff yourself before committing; do not rely on the agent to have done it.
4. **Test on the real thing.** A change counts as working when it was seen working: the game booted, the table played, the page rendered. An agent saying "it should work" does not count. A card is marked `runs` only once someone has seen it reach attract mode.
5. **Credits and licences stay intact.** AI-written code that ports or adapts other people's work keeps their credits and licence notices (see [Credits and licences](README.md#credits-and-licences)). Do not ask an agent to reproduce code whose licence you cannot honour.
6. **Keep private things private.** Do not give an AI service anything you may not share: other people's personal data, secrets, keys, or files you do not have the right to send.
7. **The human decides.** Design choices, what to support, what to publish and when to push are the maintainer's calls. An agent proposes and implements; it does not merge, release or publish on its own.

## Why this page

AI coding tools are now good enough to write a program like UnSpike, and people deserve to know when they did. Being open about it lets users judge the project for themselves, lets contributors know what is expected of them, and keeps the responsibility where it belongs: with the people who choose to ship the code.
