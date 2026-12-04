# Publishing v0.1.0

The public source tree is prepared for branch `main`. Use a GitHub identity you have authorized for public commits. GitHub lists its no-reply address in account email settings. Set the name and email in the local repository configuration using your approved values. [GitHub commit email documentation](https://docs.github.com/en/account-and-profile/how-tos/email-preferences/setting-your-commit-email-address)

~~~bat
git config --local user.name "YOUR PUBLIC DISPLAY NAME"
git config --local user.email "YOUR GITHUB NO-REPLY ADDRESS"
git status --short
git diff --cached --stat
git commit -m "Prepare UnityRecomp v0.1.0 experimental release"
git tag -a v0.1.0 -m "UnityRecomp v0.1.0 Experimental Release"
~~~

When you are ready to authorize publication, create an empty GitHub repository named UnityRecomp. Use the repository URL for your chosen owner, then publish the branch and tag. [GitHub instructions for importing local code](https://docs.github.com/en/migrations/importing-source-code/using-the-command-line-to-import-source-code/adding-locally-hosted-code-to-github)

~~~bat
git remote add origin https://github.com/YOUR-OWNER/UnityRecomp.git
git push -u origin main
git push origin v0.1.0
~~~

Use `v0.1.0` for the release tag, mark the GitHub release as a pre-release, take release notes from [CHANGELOG.md](../CHANGELOG.md) and attach `UnityRecomp-v0.1.0.zip`. Publish the source ZIP and review the GitHub asset list before submitting. [GitHub release documentation](https://docs.github.com/en/repositories/releasing-projects-on-github/managing-releases-in-a-repository)
