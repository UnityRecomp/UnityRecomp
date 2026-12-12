# Publishing a source release

Compare the candidate with the last public tag. Record code changes in the changelog and document the scope of the actual checks in the compatibility matrix.

Stage the reviewed source, original test fixtures and documentation. Scan the index and commit metadata for private identifiers, credentials, game files and proprietary dependencies. Check Git blob sizes before pushing.

Push the reviewed commit and version tag to the existing repository. Create the GitHub release for that tag with the corresponding release notes. GitHub generates source archives from the tag. For experimental versions, mark the release as a pre-release. [GitHub Releases](https://docs.github.com/en/repositories/releasing-projects-on-github/managing-releases-in-a-repository)
