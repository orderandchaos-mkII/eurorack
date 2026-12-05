<svg xmlns="http://www.w3.org/2000/svg" width="512" height="512" viewBox="0 0 512 512">
  <title>Eurorack</title>
  <desc>A modular synthesizer skiff seen from the front: a dark chassis with a waveform strip, two rotary knobs, four 3.5 mm jacks and a hanging patch cable.</desc>
  <defs>
    <linearGradient id="scope" x1="0" y1="0" x2="1" y2="1">
      <stop stop-color="{{ icon_main }}"/>
      <stop offset="1" stop-color="{{ icon_main_end }}"/>
    </linearGradient>
  </defs>
  <g transform="translate(256 256) scale(1.16) translate(-256 -256)">
    <!-- Chassis shadow and body, matching Omarchy's papercraft apps. -->
    <rect x="86" y="76" width="340" height="360" rx="24" fill="{{ icon_shadow }}" transform="translate(0 8)"/>
    <rect x="86" y="76" width="340" height="360" rx="24" fill="{{ icon_body }}" stroke="{{ icon_edge }}" stroke-width="3"/>

    <!-- Top and bottom rack rails with subtle panel divider. -->
    <rect x="108" y="96" width="296" height="10" rx="5" fill="{{ icon_edge }}" opacity=".85"/>
    <rect x="108" y="406" width="296" height="10" rx="5" fill="{{ icon_edge }}" opacity=".85"/>
    <line x1="256" y1="116" x2="256" y2="396" stroke="{{ icon_edge }}" stroke-width="3" opacity=".55"/>

    <!-- Top waveform display strip. -->
    <rect x="114" y="120" width="284" height="68" rx="14" fill="url(#scope)"/>
    <path d="M 136 154 C 154 128, 174 128, 192 154 C 210 180, 230 180, 248 154 C 266 128, 286 128, 304 154 C 322 180, 342 180, 376 154"
          fill="none" stroke="{{ icon_contrast }}" stroke-width="10" stroke-linecap="round" opacity=".5"/>

    <!-- Two rotary knobs with hard shadows and theme-colored pointers. -->
    <circle cx="182" cy="248" r="40" fill="{{ icon_shadow }}" transform="translate(0 5)"/>
    <circle cx="182" cy="248" r="40" fill="{{ icon_edge }}"/>
    <circle cx="182" cy="248" r="28" fill="{{ icon_body }}"/>
    <line x1="182" y1="248" x2="202" y2="226" stroke="{{ icon_main }}" stroke-width="8" stroke-linecap="round"/>

    <circle cx="330" cy="248" r="40" fill="{{ icon_shadow }}" transform="translate(0 5)"/>
    <circle cx="330" cy="248" r="40" fill="{{ icon_edge }}"/>
    <circle cx="330" cy="248" r="28" fill="{{ icon_body }}"/>
    <line x1="330" y1="248" x2="310" y2="226" stroke="{{ icon_mark }}" stroke-width="8" stroke-linecap="round"/>

    <!-- Four 3.5 mm patch jacks. -->
    <g>
      <circle cx="144" cy="348" r="22" fill="{{ icon_edge }}"/>
      <circle cx="144" cy="348" r="11" fill="{{ icon_contrast }}"/>
      <circle cx="218" cy="348" r="22" fill="{{ icon_edge }}"/>
      <circle cx="218" cy="348" r="11" fill="{{ icon_contrast }}"/>
      <circle cx="294" cy="348" r="22" fill="{{ icon_edge }}"/>
      <circle cx="294" cy="348" r="11" fill="{{ icon_contrast }}"/>
      <circle cx="368" cy="348" r="22" fill="{{ icon_edge }}"/>
      <circle cx="368" cy="348" r="11" fill="{{ icon_contrast }}"/>
    </g>

    <!-- Hanging patch cable in the accent mark color, with hard shadow. -->
    <path d="M 144 348 C 144 432, 368 432, 368 348" fill="none" stroke="{{ icon_shadow }}" stroke-width="18" stroke-linecap="round" opacity=".55" transform="translate(0 6)"/>
    <path d="M 144 348 C 144 432, 368 432, 368 348" fill="none" stroke="{{ icon_mark }}" stroke-width="16" stroke-linecap="round"/>
    <circle cx="144" cy="348" r="13" fill="{{ icon_mark }}"/>
    <circle cx="368" cy="348" r="13" fill="{{ icon_mark }}"/>
    <circle cx="144" cy="348" r="5" fill="{{ icon_contrast }}" opacity=".6"/>
    <circle cx="368" cy="348" r="5" fill="{{ icon_contrast }}" opacity=".6"/>
  </g>
</svg>
