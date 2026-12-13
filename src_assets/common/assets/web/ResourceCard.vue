<template>
    <!-- Orcraft Repositories -->
    <div class="card">
        <div class="card-body">
            <h2>Orcraft Host &amp; Orcraft Streaming</h2>
            <p class="mb-3">Retrouvez tous les dépôts officiels d'Orcraft sur GitHub :</p>
            <div class="d-flex flex-wrap gap-2 mt-3">
                <a class="btn btn-primary" href="https://github.com/OrsonYT/Orcraft-Host" target="_blank">
                  <SimpleIcon icon="GitHub" :size="18" class="icon"></SimpleIcon>
                  Orcraft Host (Windows)
                </a>
                <a class="btn btn-info" href="https://github.com/OrsonYT/Orcraft-Streaming-Desktop" target="_blank">
                  <SimpleIcon icon="GitHub" :size="18" class="icon"></SimpleIcon>
                  Orcraft Streaming (PC / Mac)
                </a>
                <a class="btn btn-success" href="https://github.com/OrsonYT/Orcraft-Streaming-Android" target="_blank">
                  <SimpleIcon icon="GitHub" :size="18" class="icon"></SimpleIcon>
                  Orcraft Streaming (Android)
                </a>
                <a class="btn btn-secondary" href="https://github.com/OrsonYT/Orcraft-Streaming-iOS" target="_blank">
                  <SimpleIcon icon="GitHub" :size="18" class="icon"></SimpleIcon>
                  Orcraft Streaming (iOS)
                </a>
            </div>
        </div>
    </div>

    <!-- Big Thank You to Sunshine & Moonlight -->
    <div class="card mt-4 border-primary">
        <div class="card-body">
            <h2>Un immense merci à Sunshine &amp; Moonlight ❤️</h2>
            <p class="mb-3">
                <strong>Orcraft Host</strong> et <strong>Orcraft Streaming</strong> reposent directement sur le travail incroyable des communautés open-source
                <strong>Sunshine (LizardByte)</strong> et <strong>Moonlight Game Streaming Project</strong>.
                Merci à tous les mainteneurs et contributeurs pour ces outils exceptionnels !
            </p>
            <div class="d-flex flex-wrap gap-2 mt-3">
                <a class="btn btn-outline-primary" href="https://github.com/LizardByte/Sunshine" target="_blank">
                  <SimpleIcon icon="GitHub" :size="18" class="icon"></SimpleIcon>
                  Sunshine (LizardByte)
                </a>
                <a class="btn btn-outline-info" href="https://github.com/moonlight-stream" target="_blank">
                  <SimpleIcon icon="GitHub" :size="18" class="icon"></SimpleIcon>
                  Moonlight Game Streaming
                </a>
                <a class="btn btn-outline-secondary" :href="documentationUrl" target="_blank">
                  <BookOpen :size="18" class="icon"></BookOpen>
                  {{ $t('resource_card.documentation') }}
                </a>
            </div>
        </div>
    </div>

    <!-- Legal -->
    <div class="card mt-4">
        <div class="card-body">
            <h2>{{ $t('resource_card.legal') }}</h2>
            <p>{{ $t('resource_card.legal_desc') }}</p>
            <div class="d-flex flex-wrap gap-2 mt-4">
                <a class="btn btn-danger" href="https://github.com/OrsonYT/Orcraft-Host/blob/master/LICENSE"
                    target="_blank">
                  <FileText :size="18" class="icon"></FileText>
                  {{ $t('resource_card.license') }}
                </a>
                <a class="btn btn-danger" href="https://github.com/OrsonYT/Orcraft-Host/blob/master/NOTICE"
                    target="_blank">
                  <AlertCircle :size="18" class="icon"></AlertCircle>
                  {{ $t('resource_card.third_party_notice') }}
                </a>
            </div>
        </div>
    </div>
</template>

<script>
import {
  AlertCircle,
  BookOpen,
  FileText,
} from '@lucide/vue'
import SimpleIcon from './SimpleIcon.vue'

export default {
  props: {
    installedVersionNotStable: {
      type: Boolean,
      default: false
    }
  },
  components: {
    SimpleIcon,
    AlertCircle,
    BookOpen,
    FileText,
  },
  computed: {
    documentationUrl() {
      const docsVersion = this.installedVersionNotStable ? 'master' : 'latest'
      return `https://docs.lizardbyte.dev/projects/sunshine/${docsVersion}/`
    }
  }
}
</script>
