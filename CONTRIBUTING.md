# Contributing to Wozix

Thank you for your interest in Wozix. The project is preparing its public
repository and is **not yet soliciting general contributions or accepting
support obligations**. This document records the licensing terms that will
apply when public contributions open, so the expectations are clear from the
start.

## Inbound = outbound licensing

By submitting a contribution for inclusion in project-managed paths, you agree
that your contribution is provided under the same license as the material it
modifies or joins:

- **Code and software**: **MIT License** (`SPDX-License-Identifier: MIT`), with
  copyright notice `Copyright (c) 2026 Christopher Rhodes and Wozix
  contributors`. You retain your own copyright in your contribution.
- **Documentation and documentation prose**: **Creative Commons Attribution
  4.0 International** (`SPDX-License-Identifier: CC-BY-4.0`).
- **Code examples inside documentation**: **MIT** unless explicitly noted
  otherwise.
- **Third-party files**: their existing license, untouched. Do not relicense
  upstream or third-party material.

Do not submit material you do not have the right to license under these terms.
If your contribution incorporates third-party code, documentation, media, or
assets, identify the source, copyright holder, license, and any required notice
so it can be recorded in `THIRD_PARTY_NOTICES.md` and `REUSE.toml`.

## No mandatory CLA at this stage

The project does **not** require a Contributor License Agreement (CLA) at this
stage. Inbound=outbound licensing under MIT/CC-BY-4.0 is intended to keep
contribution simple and preserve your copyright. The project does not ask for
copyright assignment and does not claim ownership of your contributions beyond
the inbound=outbound license. This policy may be revisited only with clear
notice before any future change applies to new contributions.

## AI-assisted contributions and transparency

AI-assisted development is welcome when disclosed transparently. If you use an
AI coding assistant or generate material with AI tools, please describe that
assistance in your contribution notes and preserve authentic commit metadata
where appropriate. You are responsible for ensuring you have the right to
submit the contribution, for reviewing generated material, and for confirming
that no third-party copyrighted material or restricted license is introduced
without attribution. Do not present AI tools or agents as legal copyright
holders, and do not manufacture authorship claims.

## Practical expectations for contributions

- Keep changes focused and include tests or verification evidence where
  applicable.
- Add machine-readable SPDX metadata through `REUSE.toml` rather than
  rewriting historical commits or adding repetitive license headers.
- Preserve existing copyright notices, upstream attribution, and third-party
  license texts, including the verbatim upstream texts under `LICENSES/upstream/`
  (for example `CiderPress-II-LegalStuff.txt` and
  `CiderPress-II-CC-BY-SA-4.0.txt`).
- Do not add restrictions to the MIT License or apply MIT/CC-BY-4.0 to
  branding artwork; branding assets follow `BRANDING.md` and
  `LicenseRef-Wozix-Branding`.
- Do not submit ROMs, disk images, proprietary toolchain binaries, upstream
  `maux` release-disk fixtures, GPL test programs, or other excluded material.
  The fail-closed licensing gate blocks these and must pass before publication.
- Be respectful, accurate, and clear about affiliation; forks must identify
  themselves as forks rather than official Wozix distributions.

## Copyright and attribution

The canonical project notice for Wozix-originated software is:

```text
Copyright (c) 2026 Christopher Rhodes and Wozix contributors
```

Wozix builds on the MIT-licensed `maux` project by Matt Jenkins and
contributors; upstream copyright and license notices are preserved. Existing
contributors and copyright holders retain their rights in their work.

## Contact

Contributions and questions can be handled through the public issue tracker
at `https://github.com/arreyder/wozix`. The project is not yet soliciting
general contributions or accepting support obligations; please open an issue
to discuss proposed work before sending a pull request.
